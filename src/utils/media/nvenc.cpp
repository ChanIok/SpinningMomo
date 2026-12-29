#include "utils/media/nvenc.hpp"

#include "vendor/std.hpp"

#include "vendor/windows/mfapi.hpp"

#include "utils/logger/logger.hpp"

namespace utils::media::nvenc {
namespace {

using Clock = std::chrono::steady_clock;

constexpr UINT k_nvidia_vendor_id = 0x10DE;
constexpr std::uint32_t k_required_driver_api_version =
    (NVENCAPI_MAJOR_VERSION << 4) | NVENCAPI_MINOR_VERSION;
// NVENC VBR+targetQuality 下 maxBitRate=0 会触发驱动内置低上限（4K HEVC 被锁死在 ~33 Mbps）；
// 显式设为 500 Mbps（与设置页最大码率上限对齐）既不干扰正常画质，又可兜底极端高噪点画面。
constexpr std::uint32_t k_vbr_max_bitrate = 500'000'000;

using CreateInstanceFn = NVENCSTATUS(NVENCAPI*)(NV_ENCODE_API_FUNCTION_LIST*);
using GetMaxSupportedVersionFn = NVENCSTATUS(NVENCAPI*)(uint32_t*);

auto status_name(NVENCSTATUS status) -> std::string_view {
  switch (status) {
    case NV_ENC_SUCCESS:
      return "NV_ENC_SUCCESS";
    case NV_ENC_ERR_NO_ENCODE_DEVICE:
      return "NV_ENC_ERR_NO_ENCODE_DEVICE";
    case NV_ENC_ERR_UNSUPPORTED_DEVICE:
      return "NV_ENC_ERR_UNSUPPORTED_DEVICE";
    case NV_ENC_ERR_INVALID_ENCODERDEVICE:
      return "NV_ENC_ERR_INVALID_ENCODERDEVICE";
    case NV_ENC_ERR_INVALID_DEVICE:
      return "NV_ENC_ERR_INVALID_DEVICE";
    case NV_ENC_ERR_DEVICE_NOT_EXIST:
      return "NV_ENC_ERR_DEVICE_NOT_EXIST";
    case NV_ENC_ERR_INVALID_PTR:
      return "NV_ENC_ERR_INVALID_PTR";
    case NV_ENC_ERR_INVALID_EVENT:
      return "NV_ENC_ERR_INVALID_EVENT";
    case NV_ENC_ERR_INVALID_PARAM:
      return "NV_ENC_ERR_INVALID_PARAM";
    case NV_ENC_ERR_INVALID_CALL:
      return "NV_ENC_ERR_INVALID_CALL";
    case NV_ENC_ERR_OUT_OF_MEMORY:
      return "NV_ENC_ERR_OUT_OF_MEMORY";
    case NV_ENC_ERR_ENCODER_NOT_INITIALIZED:
      return "NV_ENC_ERR_ENCODER_NOT_INITIALIZED";
    case NV_ENC_ERR_UNSUPPORTED_PARAM:
      return "NV_ENC_ERR_UNSUPPORTED_PARAM";
    case NV_ENC_ERR_LOCK_BUSY:
      return "NV_ENC_ERR_LOCK_BUSY";
    case NV_ENC_ERR_NOT_ENOUGH_BUFFER:
      return "NV_ENC_ERR_NOT_ENOUGH_BUFFER";
    case NV_ENC_ERR_INVALID_VERSION:
      return "NV_ENC_ERR_INVALID_VERSION";
    case NV_ENC_ERR_MAP_FAILED:
      return "NV_ENC_ERR_MAP_FAILED";
    case NV_ENC_ERR_NEED_MORE_INPUT:
      return "NV_ENC_ERR_NEED_MORE_INPUT";
    case NV_ENC_ERR_ENCODER_BUSY:
      return "NV_ENC_ERR_ENCODER_BUSY";
    case NV_ENC_ERR_EVENT_NOT_REGISTERD:
      return "NV_ENC_ERR_EVENT_NOT_REGISTERD";
    case NV_ENC_ERR_GENERIC:
      return "NV_ENC_ERR_GENERIC";
    case NV_ENC_ERR_INCOMPATIBLE_CLIENT_KEY:
      return "NV_ENC_ERR_INCOMPATIBLE_CLIENT_KEY";
    case NV_ENC_ERR_UNIMPLEMENTED:
      return "NV_ENC_ERR_UNIMPLEMENTED";
    case NV_ENC_ERR_RESOURCE_REGISTER_FAILED:
      return "NV_ENC_ERR_RESOURCE_REGISTER_FAILED";
    case NV_ENC_ERR_RESOURCE_NOT_REGISTERED:
      return "NV_ENC_ERR_RESOURCE_NOT_REGISTERED";
    case NV_ENC_ERR_RESOURCE_NOT_MAPPED:
      return "NV_ENC_ERR_RESOURCE_NOT_MAPPED";
    case NV_ENC_ERR_NEED_MORE_OUTPUT:
      return "NV_ENC_ERR_NEED_MORE_OUTPUT";
    default:
      return "NV_ENC_ERR_UNKNOWN";
  }
}

auto format_status(const Session& session, std::string_view action, NVENCSTATUS status)
    -> std::string {
  const char* detail = nullptr;
  if (session.encoder && session.api.nvEncGetLastErrorString) {
    detail = session.api.nvEncGetLastErrorString(session.encoder);
    while (detail && *detail == ':') {
      ++detail;
    }
  }

  if (detail && *detail) {
    return std::format("{}: {} ({}): {}", action, status_name(status), static_cast<int>(status),
                       detail);
  }
  return std::format("{}: {} ({})", action, status_name(status), static_cast<int>(status));
}

auto guids_equal(const GUID& a, const GUID& b) -> bool {
  return std::memcmp(&a, &b, sizeof(GUID)) == 0;
}

auto query_cap(const Session& session, const GUID& codec_guid, NV_ENC_CAPS cap)
    -> std::expected<int, NVENCSTATUS> {
  NV_ENC_CAPS_PARAM param{};
  param.version = NV_ENC_CAPS_PARAM_VER;
  param.capsToQuery = cap;

  int value = 0;
  const auto status = session.api.nvEncGetEncodeCaps(session.encoder, codec_guid, &param, &value);
  if (status != NV_ENC_SUCCESS) {
    return std::unexpected(status);
  }
  return value;
}

auto codec_supported(const Session& session, const GUID& codec_guid)
    -> std::expected<bool, OpenError> {
  std::uint32_t count = 0;
  auto status = session.api.nvEncGetEncodeGUIDCount(session.encoder, &count);
  if (status != NV_ENC_SUCCESS) {
    return std::unexpected(OpenError{OpenFailureKind::Failed,
                                     format_status(session, "nvEncGetEncodeGUIDCount", status)});
  }
  if (!count) {
    return false;
  }

  std::vector<GUID> guids(count);
  status = session.api.nvEncGetEncodeGUIDs(session.encoder, guids.data(), count, &count);
  if (status != NV_ENC_SUCCESS) {
    return std::unexpected(
        OpenError{OpenFailureKind::Failed, format_status(session, "nvEncGetEncodeGUIDs", status)});
  }
  guids.resize(count);

  return std::ranges::any_of(guids,
                             [&](const GUID& guid) { return guids_equal(guid, codec_guid); });
}

auto profile_supported(const Session& session, const GUID& codec_guid, const GUID& profile_guid)
    -> std::expected<bool, OpenError> {
  std::uint32_t count = 0;
  auto status = session.api.nvEncGetEncodeProfileGUIDCount(session.encoder, codec_guid, &count);
  if (status != NV_ENC_SUCCESS) {
    return std::unexpected(OpenError{
        OpenFailureKind::Failed, format_status(session, "nvEncGetEncodeProfileGUIDCount", status)});
  }
  if (!count) {
    return false;
  }

  std::vector<GUID> guids(count);
  status = session.api.nvEncGetEncodeProfileGUIDs(session.encoder, codec_guid, guids.data(), count,
                                                  &count);
  if (status != NV_ENC_SUCCESS) {
    return std::unexpected(OpenError{OpenFailureKind::Failed,
                                     format_status(session, "nvEncGetEncodeProfileGUIDs", status)});
  }
  guids.resize(count);

  return std::ranges::any_of(guids,
                             [&](const GUID& guid) { return guids_equal(guid, profile_guid); });
}

auto input_format_supported(const Session& session, const GUID& codec_guid,
                            NV_ENC_BUFFER_FORMAT format) -> std::expected<bool, OpenError> {
  std::uint32_t count = 0;
  auto status = session.api.nvEncGetInputFormatCount(session.encoder, codec_guid, &count);
  if (status != NV_ENC_SUCCESS) {
    return std::unexpected(OpenError{OpenFailureKind::Failed,
                                     format_status(session, "nvEncGetInputFormatCount", status)});
  }
  if (!count) {
    return false;
  }

  std::vector<NV_ENC_BUFFER_FORMAT> formats(count);
  status =
      session.api.nvEncGetInputFormats(session.encoder, codec_guid, formats.data(), count, &count);
  if (status != NV_ENC_SUCCESS) {
    return std::unexpected(
        OpenError{OpenFailureKind::Failed, format_status(session, "nvEncGetInputFormats", status)});
  }
  formats.resize(count);

  return std::ranges::contains(formats, format);
}

auto codec_label(Codec codec) -> std::string_view {
  return codec == Codec::H265 ? "HEVC" : "H.264";
}

auto rate_control_summary(const EncodeConfig& config) -> std::string {
  switch (config.rate_control) {
    case RateControl::CBR:
      return std::format("CBR(bitrate={}, vbv={})", config.bitrate, config.bitrate);
    case RateControl::VBR: {
      const auto [cq_int, cq_lsb] = map_vbr_quality_to_cq_fixed88(config.quality);
      const double cq = static_cast<double>(cq_int) + static_cast<double>(cq_lsb) / 256.0;
      return std::format("VBR(quality={}->CQ={:.2f})", config.quality, cq);
    }
    case RateControl::ConstQP:
      return std::format("ConstQP(qp={})", std::clamp<std::uint32_t>(config.qp, 0, 51));
  }
  return "Unknown";
}

auto configure_vui(NV_ENC_CONFIG_H264_VUI_PARAMETERS& vui, bool hdr) -> void {
  vui.videoSignalTypePresentFlag = 1;
  vui.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_UNSPECIFIED;
  vui.videoFullRangeFlag = 0;
  vui.colourDescriptionPresentFlag = 1;
  if (hdr) {
    vui.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT2020;
    vui.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_SMPTE2084;
    vui.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT2020_NCL;
  } else {
    vui.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
    vui.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709;
    vui.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT709;
  }
}

auto move_session(Session& dest, Session& src) noexcept -> void {
  dest.module = std::move(src.module);
  dest.api = src.api;
  src.api = {};
  dest.encoder = std::exchange(src.encoder, nullptr);
  dest.buffer_format = src.buffer_format;
  dest.width = src.width;
  dest.height = src.height;
  dest.slots = std::move(src.slots);
  dest.in_flight_order = std::move(src.in_flight_order);
  dest.eos_event = std::move(src.eos_event);
  dest.eos_event_registered = std::exchange(src.eos_event_registered, false);
  dest.eos_submitted = std::exchange(src.eos_submitted, false);
  dest.eos_completed = std::exchange(src.eos_completed, false);
  dest.sequence_header = std::move(src.sequence_header);
  dest.summary = std::move(src.summary);
  dest.driver_api_major = src.driver_api_major;
  dest.driver_api_minor = src.driver_api_minor;
  dest.peak_in_flight = src.peak_in_flight;
  dest.total_completed = src.total_completed;
  dest.max_hold_ms = src.max_hold_ms;
}

}  // namespace

Session::~Session() { destroy(*this); }

Session::Session(Session&& other) noexcept { move_session(*this, other); }

auto Session::operator=(Session&& other) noexcept -> Session& {
  if (this != &other) {
    destroy(*this);
    move_session(*this, other);
  }
  return *this;
}

auto map_vbr_quality_to_cq_fixed88(std::uint32_t quality) -> std::pair<std::uint8_t, std::uint8_t> {
  const auto clamped = std::clamp<std::uint32_t>(quality, 0, 100);
  const double cq = 47.0 - (static_cast<double>(clamped) / 100.0) * 30.0;
  const auto fixed = static_cast<std::uint32_t>(std::lround(cq * 256.0));
  const auto integer = static_cast<std::uint8_t>(std::clamp<std::uint32_t>(fixed >> 8, 1, 51));
  const auto fractional = static_cast<std::uint8_t>(integer == 51 ? 0 : (fixed & 0xFF));
  return {integer, fractional};
}

auto open(ID3D11Device* device, const DXGI_ADAPTER_DESC& adapter_desc, const EncodeConfig& config,
          std::span<ID3D11Texture2D* const> input_textures) -> std::expected<Session, OpenError> {
  if (!device || input_textures.empty()) {
    return std::unexpected(
        OpenError{OpenFailureKind::Failed, "NVENC open requires a D3D11 device and input slots"});
  }
  if (!config.width || !config.height || !config.fps) {
    return std::unexpected(
        OpenError{OpenFailureKind::Failed, "NVENC open requires positive dimensions and FPS"});
  }
  if (config.fps > std::numeric_limits<std::uint32_t>::max() / 2) {
    return std::unexpected(
        OpenError{OpenFailureKind::Failed, "Recording FPS overflows the two-second GOP size"});
  }
  if (config.enable_hdr && config.codec != Codec::H265) {
    return std::unexpected(
        OpenError{OpenFailureKind::Unsupported, "NVENC HDR10 requires HEVC Main10"});
  }

  // 严格按当前录制的 D3D11 适配器判断，避免核显/独显并存时误启用
  if (adapter_desc.VendorId != k_nvidia_vendor_id) {
    return std::unexpected(
        OpenError{OpenFailureKind::Unsupported,
                  std::format("Selected D3D11 adapter vendor 0x{:04X} is not NVIDIA",
                              adapter_desc.VendorId)});
  }

  Session session;
  session.width = config.width;
  session.height = config.height;
  session.buffer_format =
      config.enable_hdr ? NV_ENC_BUFFER_FORMAT_YUV420_10BIT : NV_ENC_BUFFER_FORMAT_NV12;

  // 仅从 System32 加载驱动提供的 nvEncodeAPI64.dll，避免 DLL 劫持和无驱动环境噪音
  session.module.reset(LoadLibraryExW(L"nvEncodeAPI64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
  if (!session.module) {
    return std::unexpected(
        OpenError{OpenFailureKind::Unsupported,
                  std::format("nvEncodeAPI64.dll unavailable (Win32 error {})", GetLastError())});
  }

  const auto get_max_ver = reinterpret_cast<GetMaxSupportedVersionFn>(
      GetProcAddress(session.module.get(), "NvEncodeAPIGetMaxSupportedVersion"));
  const auto create_instance = reinterpret_cast<CreateInstanceFn>(
      GetProcAddress(session.module.get(), "NvEncodeAPICreateInstance"));
  if (!get_max_ver || !create_instance) {
    return std::unexpected(OpenError{OpenFailureKind::Unsupported,
                                     "nvEncodeAPI64.dll is missing required entry points"});
  }

  // NvEncodeAPIGetMaxSupportedVersion 按 (major << 4) | minor 编码，不同于 NVENCAPI_VERSION
  std::uint32_t driver_ver = 0;
  if (const auto status = get_max_ver(&driver_ver); status != NV_ENC_SUCCESS) {
    return std::unexpected(
        OpenError{OpenFailureKind::Unsupported,
                  std::format("NvEncodeAPIGetMaxSupportedVersion failed: {} ({})",
                              status_name(status), static_cast<int>(status))});
  }

  session.driver_api_major = driver_ver >> 4;
  session.driver_api_minor = driver_ver & 0xF;
  if (driver_ver < k_required_driver_api_version) {
    return std::unexpected(OpenError{
        OpenFailureKind::Unsupported,
        std::format(
            "NVIDIA driver NVENC API {}.{} < required {}.{} (requires Windows driver >= 551.76)",
            session.driver_api_major, session.driver_api_minor, NVENCAPI_MAJOR_VERSION,
            NVENCAPI_MINOR_VERSION)});
  }

  session.api.version = NV_ENCODE_API_FUNCTION_LIST_VER;
  if (const auto status = create_instance(&session.api); status != NV_ENC_SUCCESS) {
    return std::unexpected(OpenError{OpenFailureKind::Failed,
                                     std::format("NvEncodeAPICreateInstance failed: {} ({})",
                                                 status_name(status), static_cast<int>(status))});
  }

  NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS open_params{};
  open_params.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
  open_params.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX;
  open_params.device = device;
  open_params.apiVersion = NVENCAPI_VERSION;

  if (const auto status = session.api.nvEncOpenEncodeSessionEx(&open_params, &session.encoder);
      status != NV_ENC_SUCCESS) {
    const auto kind =
        (status == NV_ENC_ERR_NO_ENCODE_DEVICE || status == NV_ENC_ERR_UNSUPPORTED_DEVICE ||
         status == NV_ENC_ERR_INVALID_VERSION)
            ? OpenFailureKind::Unsupported
            : OpenFailureKind::Failed;
    return std::unexpected(
        OpenError{kind, format_status(session, "nvEncOpenEncodeSessionEx", status)});
  }

  const GUID codec_guid =
      config.codec == Codec::H265 ? NV_ENC_CODEC_HEVC_GUID : NV_ENC_CODEC_H264_GUID;
  const GUID profile_guid =
      config.codec == Codec::H264
          ? NV_ENC_H264_PROFILE_HIGH_GUID
          : (config.enable_hdr ? NV_ENC_HEVC_PROFILE_MAIN10_GUID : NV_ENC_HEVC_PROFILE_MAIN_GUID);

  // 初始化前逐项校验编解码器、Profile、输入像素格式、异步能力、10-bit 与分辨率范围
  auto has_codec = codec_supported(session, codec_guid);
  if (!has_codec) {
    return std::unexpected(has_codec.error());
  }
  if (!*has_codec) {
    return std::unexpected(
        OpenError{OpenFailureKind::Unsupported,
                  std::format("NVENC does not support codec {}", codec_label(config.codec))});
  }

  auto has_profile = profile_supported(session, codec_guid, profile_guid);
  if (!has_profile) {
    return std::unexpected(has_profile.error());
  }
  if (!*has_profile) {
    return std::unexpected(
        OpenError{OpenFailureKind::Unsupported,
                  std::format("NVENC does not support required profile for {} (HDR={})",
                              codec_label(config.codec), config.enable_hdr)});
  }

  auto has_input_fmt = input_format_supported(session, codec_guid, session.buffer_format);
  if (!has_input_fmt) {
    return std::unexpected(has_input_fmt.error());
  }
  if (!*has_input_fmt) {
    return std::unexpected(
        OpenError{OpenFailureKind::Unsupported,
                  std::format("NVENC does not support input format {}",
                              config.enable_hdr ? "P010/YUV420_10BIT" : "NV12")});
  }

  auto async_cap = query_cap(session, codec_guid, NV_ENC_CAPS_ASYNC_ENCODE_SUPPORT);
  if (!async_cap || *async_cap <= 0) {
    return std::unexpected(OpenError{OpenFailureKind::Unsupported,
                                     "NVENC device does not support async event encoding"});
  }

  if (config.enable_hdr) {
    auto ten_bit_cap = query_cap(session, codec_guid, NV_ENC_CAPS_SUPPORT_10BIT_ENCODE);
    if (!ten_bit_cap || *ten_bit_cap <= 0) {
      return std::unexpected(
          OpenError{OpenFailureKind::Unsupported, "NVENC device does not support 10-bit HEVC"});
    }
  }

  const auto min_w = query_cap(session, codec_guid, NV_ENC_CAPS_WIDTH_MIN).value_or(0);
  const auto max_w = query_cap(session, codec_guid, NV_ENC_CAPS_WIDTH_MAX).value_or(0);
  const auto min_h = query_cap(session, codec_guid, NV_ENC_CAPS_HEIGHT_MIN).value_or(0);
  const auto max_h = query_cap(session, codec_guid, NV_ENC_CAPS_HEIGHT_MAX).value_or(0);
  if ((min_w > 0 && config.width < static_cast<std::uint32_t>(min_w)) ||
      (max_w > 0 && config.width > static_cast<std::uint32_t>(max_w)) ||
      (min_h > 0 && config.height < static_cast<std::uint32_t>(min_h)) ||
      (max_h > 0 && config.height > static_cast<std::uint32_t>(max_h))) {
    return std::unexpected(
        OpenError{OpenFailureKind::Unsupported,
                  std::format("NVENC does not support resolution {}x{} (bounds {}..{} x {}..{})",
                              config.width, config.height, min_w, max_w, min_h, max_h)});
  }

  // 两种编码格式都以 P3 HQ 为基线，保留预设的参考帧策略。
  const GUID preset_guid = NV_ENC_PRESET_P3_GUID;
  NV_ENC_PRESET_CONFIG preset_cfg{};
  preset_cfg.version = NV_ENC_PRESET_CONFIG_VER;
  preset_cfg.presetCfg.version = NV_ENC_CONFIG_VER;
  if (const auto status = session.api.nvEncGetEncodePresetConfigEx(
          session.encoder, codec_guid, preset_guid, NV_ENC_TUNING_INFO_HIGH_QUALITY, &preset_cfg);
      status != NV_ENC_SUCCESS) {
    return std::unexpected(OpenError{
        OpenFailureKind::Failed, format_status(session, "nvEncGetEncodePresetConfigEx", status)});
  }

  NV_ENC_CONFIG enc_cfg = preset_cfg.presetCfg;
  enc_cfg.version = NV_ENC_CONFIG_VER;
  enc_cfg.profileGUID = profile_guid;
  enc_cfg.gopLength = config.fps * 2;
  enc_cfg.frameIntervalP = 1;  // IPPP，严格零 B 帧重排序（PTS = DTS）
  enc_cfg.frameFieldMode = NV_ENC_PARAMS_FRAME_FIELD_MODE_FRAME;

  auto& rc = enc_cfg.rcParams;
  rc.enableLookahead = 0;
  rc.lookaheadDepth = 0;
  rc.zeroReorderDelay = 1;
  rc.enableAQ = 0;
  rc.enableTemporalAQ = 0;
  rc.multiPass = NV_ENC_MULTI_PASS_DISABLED;
  rc.enableMinQP = 0;
  rc.enableMaxQP = 0;
  rc.enableInitialRCQP = 0;
  rc.targetQuality = 0;
  rc.targetQualityLSB = 0;
  rc.averageBitRate = 0;
  rc.maxBitRate = 0;
  rc.vbvBufferSize = 0;
  rc.vbvInitialDelay = 0;

  switch (config.rate_control) {
    case RateControl::CBR:
      rc.rateControlMode = NV_ENC_PARAMS_RC_CBR;
      rc.averageBitRate = config.bitrate;
      rc.vbvBufferSize = config.bitrate;  // 本地录屏使用 1 秒 VBV，避免过紧压碎单帧画质
      break;

    case RateControl::VBR: {
      rc.rateControlMode = NV_ENC_PARAMS_RC_VBR;
      rc.maxBitRate = k_vbr_max_bitrate;
      const auto [tq, tq_lsb] = map_vbr_quality_to_cq_fixed88(config.quality);
      rc.targetQuality = tq;
      rc.targetQualityLSB = tq_lsb;
      break;
    }

    case RateControl::ConstQP: {
      rc.rateControlMode = NV_ENC_PARAMS_RC_CONSTQP;
      const auto qp = std::clamp<std::uint32_t>(config.qp, 0, 51);
      rc.constQP = {qp, qp, qp};
      break;
    }
  }

  if (config.codec == Codec::H264) {
    auto& h264 = enc_cfg.encodeCodecConfig.h264Config;
    h264.idrPeriod = enc_cfg.gopLength;
    h264.repeatSPSPPS = 1;
    h264.disableSPSPPS = 0;
    h264.enableFillerDataInsertion = 0;
    h264.sliceMode = 3;
    h264.sliceModeData = 1;
    h264.chromaFormatIDC = 1;
    h264.inputBitDepth = NV_ENC_BIT_DEPTH_8;
    h264.outputBitDepth = NV_ENC_BIT_DEPTH_8;
    h264.useBFramesAsRef = NV_ENC_BFRAME_REF_MODE_DISABLED;
    h264.outputPictureTimingSEI = 1;
    h264.outputBufferingPeriodSEI = config.rate_control == RateControl::CBR ? 1 : 0;
    configure_vui(h264.h264VUIParameters, false);
  } else {
    auto& hevc = enc_cfg.encodeCodecConfig.hevcConfig;
    hevc.tier = NV_ENC_TIER_HEVC_HIGH;
    hevc.idrPeriod = enc_cfg.gopLength;
    hevc.repeatSPSPPS = 1;
    hevc.disableSPSPPS = 0;
    hevc.enableFillerDataInsertion = 0;
    hevc.sliceMode = 3;
    hevc.sliceModeData = 1;
    hevc.chromaFormatIDC = 1;
    hevc.inputBitDepth = config.enable_hdr ? NV_ENC_BIT_DEPTH_10 : NV_ENC_BIT_DEPTH_8;
    hevc.outputBitDepth = config.enable_hdr ? NV_ENC_BIT_DEPTH_10 : NV_ENC_BIT_DEPTH_8;
    hevc.useBFramesAsRef = NV_ENC_BFRAME_REF_MODE_DISABLED;
    hevc.outputPictureTimingSEI = 1;
    hevc.outputBufferingPeriodSEI = config.rate_control == RateControl::CBR ? 1 : 0;
    configure_vui(hevc.hevcVUIParameters, config.enable_hdr);
  }

  NV_ENC_INITIALIZE_PARAMS init_params{};
  init_params.version = NV_ENC_INITIALIZE_PARAMS_VER;
  init_params.encodeGUID = codec_guid;
  init_params.presetGUID = preset_guid;
  init_params.tuningInfo = NV_ENC_TUNING_INFO_HIGH_QUALITY;
  init_params.encodeWidth = config.width;
  init_params.encodeHeight = config.height;
  init_params.darWidth = config.width;
  init_params.darHeight = config.height;
  init_params.frameRateNum = config.fps;
  init_params.frameRateDen = 1;
  init_params.enableEncodeAsync = 1;
  init_params.enablePTD = 1;
  init_params.encodeConfig = &enc_cfg;

  if (const auto status = session.api.nvEncInitializeEncoder(session.encoder, &init_params);
      status != NV_ENC_SUCCESS) {
    return std::unexpected(OpenError{OpenFailureKind::Failed,
                                     format_status(session, "nvEncInitializeEncoder", status)});
  }

  // 在同一视频线程提取 Annex-B 参数集，供分片 MP4 写入 MF_MT_MPEG_SEQUENCE_HEADER
  std::array<std::uint8_t, NV_MAX_SEQ_HDR_LEN> seq_buf{};
  std::uint32_t seq_size = 0;
  NV_ENC_SEQUENCE_PARAM_PAYLOAD seq_payload{};
  seq_payload.version = NV_ENC_SEQUENCE_PARAM_PAYLOAD_VER;
  seq_payload.spsppsBuffer = seq_buf.data();
  seq_payload.inBufferSize = static_cast<std::uint32_t>(seq_buf.size());
  seq_payload.outSPSPPSPayloadSize = &seq_size;

  if (const auto status = session.api.nvEncGetSequenceParams(session.encoder, &seq_payload);
      status != NV_ENC_SUCCESS) {
    return std::unexpected(OpenError{OpenFailureKind::Failed,
                                     format_status(session, "nvEncGetSequenceParams", status)});
  }
  if (!seq_size || seq_size > seq_buf.size()) {
    return std::unexpected(OpenError{
        OpenFailureKind::Failed,
        std::format("nvEncGetSequenceParams returned invalid payload size: {}", seq_size)});
  }
  session.sequence_header.assign(seq_buf.begin(), seq_buf.begin() + seq_size);

  // 为全部输入纹理注册 D3D11 资源、独立码流缓冲与完成事件
  session.slots.resize(input_textures.size());
  for (std::size_t i = 0; i < input_textures.size(); ++i) {
    auto* tex = input_textures[i];
    if (!tex) {
      return std::unexpected(OpenError{OpenFailureKind::Failed, "Null D3D11 input texture slot"});
    }

    // 4K 游戏显存压力下降低被 WDDM 驱逐出显存的风险
    tex->SetEvictionPriority(DXGI_RESOURCE_PRIORITY_MAXIMUM);

    auto& slot = session.slots[i];

    NV_ENC_REGISTER_RESOURCE reg{};
    reg.version = NV_ENC_REGISTER_RESOURCE_VER;
    reg.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX;
    reg.resourceToRegister = tex;
    reg.width = config.width;
    reg.height = config.height;
    reg.pitch = 0;
    reg.bufferFormat = session.buffer_format;
    reg.bufferUsage = NV_ENC_INPUT_IMAGE;

    if (const auto status = session.api.nvEncRegisterResource(session.encoder, &reg);
        status != NV_ENC_SUCCESS) {
      return std::unexpected(OpenError{OpenFailureKind::Failed,
                                       format_status(session, "nvEncRegisterResource", status)});
    }
    slot.resource = reg.registeredResource;

    NV_ENC_CREATE_BITSTREAM_BUFFER bs{};
    bs.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
    if (const auto status = session.api.nvEncCreateBitstreamBuffer(session.encoder, &bs);
        status != NV_ENC_SUCCESS) {
      return std::unexpected(OpenError{
          OpenFailureKind::Failed, format_status(session, "nvEncCreateBitstreamBuffer", status)});
    }
    slot.bitstream = bs.bitstreamBuffer;

    if (const HRESULT hr = slot.event.create(wil::EventOptions::ManualReset); FAILED(hr)) {
      return std::unexpected(OpenError{OpenFailureKind::Failed,
                                       utils::media::mft::hr_error("Create NVENC slot event", hr)});
    }

    NV_ENC_EVENT_PARAMS ev{};
    ev.version = NV_ENC_EVENT_PARAMS_VER;
    ev.completionEvent = slot.event.get();
    if (const auto status = session.api.nvEncRegisterAsyncEvent(session.encoder, &ev);
        status != NV_ENC_SUCCESS) {
      return std::unexpected(OpenError{OpenFailureKind::Failed,
                                       format_status(session, "nvEncRegisterAsyncEvent", status)});
    }
    slot.event_registered = true;
  }

  // 独立注册 EOS 完成事件，绝不复用仍在途的帧槽事件
  if (const HRESULT hr = session.eos_event.create(wil::EventOptions::ManualReset); FAILED(hr)) {
    return std::unexpected(OpenError{OpenFailureKind::Failed,
                                     utils::media::mft::hr_error("Create NVENC EOS event", hr)});
  }
  NV_ENC_EVENT_PARAMS eos_ev{};
  eos_ev.version = NV_ENC_EVENT_PARAMS_VER;
  eos_ev.completionEvent = session.eos_event.get();
  if (const auto status = session.api.nvEncRegisterAsyncEvent(session.encoder, &eos_ev);
      status != NV_ENC_SUCCESS) {
    return std::unexpected(OpenError{
        OpenFailureKind::Failed, format_status(session, "nvEncRegisterAsyncEvent(EOS)", status)});
  }
  session.eos_event_registered = true;

  session.summary = std::format(
      "NVENC native async (API {}.{} / header {}.{}, codec={}, preset=P3, tune=HQ, multipass=off, "
      "aq=off, B=0, lookahead=0, refs=preset, rc={}, seq_hdr={}B, slots={})",
      session.driver_api_major, session.driver_api_minor, NVENCAPI_MAJOR_VERSION,
      NVENCAPI_MINOR_VERSION, codec_label(config.codec), rate_control_summary(config),
      session.sequence_header.size(), session.slots.size());

  return session;
}

auto find_free_slot(const Session& session) -> std::optional<std::uint32_t> {
  for (std::size_t i = 0; i < session.slots.size(); ++i) {
    if (!session.slots[i].in_flight) {
      return static_cast<std::uint32_t>(i);
    }
  }
  return std::nullopt;
}

auto in_flight_count(const Session& session) -> std::uint32_t {
  return static_cast<std::uint32_t>(session.in_flight_order.size());
}

auto submit_slot(Session& session, std::uint32_t slot_index, LONGLONG pts, LONGLONG duration,
                 bool discontinuity) -> std::expected<SubmitResult, std::string> {
  if (!session.encoder || slot_index >= session.slots.size()) {
    return std::unexpected("Invalid NVENC slot submission");
  }

  auto& slot = session.slots[slot_index];
  if (slot.in_flight || slot.mapped) {
    return std::unexpected("NVENC slot is already in flight");
  }

  slot.event.ResetEvent();

  NV_ENC_MAP_INPUT_RESOURCE map{};
  map.version = NV_ENC_MAP_INPUT_RESOURCE_VER;
  map.registeredResource = slot.resource;
  if (const auto status = session.api.nvEncMapInputResource(session.encoder, &map);
      status != NV_ENC_SUCCESS) {
    return std::unexpected(format_status(session, "nvEncMapInputResource", status));
  }
  slot.mapped = map.mappedResource;

  NV_ENC_PIC_PARAMS pic{};
  pic.version = NV_ENC_PIC_PARAMS_VER;
  pic.inputWidth = session.width;
  pic.inputHeight = session.height;
  pic.inputPitch = session.width;
  pic.inputBuffer = slot.mapped;
  pic.bufferFmt = map.mappedBufferFmt;
  pic.outputBitstream = slot.bitstream;
  pic.completionEvent = slot.event.get();
  pic.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
  pic.inputTimeStamp = static_cast<std::uint64_t>(pts);
  pic.inputDuration = static_cast<std::uint64_t>(duration > 0 ? duration : 1);

  const auto status = session.api.nvEncEncodePicture(session.encoder, &pic);
  if (status == NV_ENC_ERR_ENCODER_BUSY) {
    // 只有成功解除映射后才能把槽位当作空闲继续复用；Unmap 失败必须升级为致命错误
    const auto unmap_status = session.api.nvEncUnmapInputResource(session.encoder, slot.mapped);
    if (unmap_status != NV_ENC_SUCCESS) {
      return std::unexpected(format_status(session, "nvEncUnmapInputResource(Busy)", unmap_status));
    }
    slot.mapped = nullptr;
    return SubmitResult::Busy;
  }
  if (status != NV_ENC_SUCCESS && status != NV_ENC_ERR_NEED_MORE_INPUT) {
    if (session.api.nvEncUnmapInputResource(session.encoder, slot.mapped) == NV_ENC_SUCCESS) {
      slot.mapped = nullptr;
    }
    return std::unexpected(format_status(session, "nvEncEncodePicture", status));
  }

  slot.in_flight = true;
  slot.pts = pts;
  slot.duration = duration > 0 ? duration : 1;
  slot.discontinuity = discontinuity;
  slot.submitted_at = Clock::now();
  session.in_flight_order.push_back(slot_index);
  session.peak_in_flight =
      std::max<std::uint32_t>(session.peak_in_flight, in_flight_count(session));

  return SubmitResult::Accepted;
}

auto try_collect(Session& session) -> std::expected<std::optional<CollectedFrame>, std::string> {
  if (session.in_flight_order.empty()) {
    return std::nullopt;
  }

  const auto slot_index = session.in_flight_order.front();
  auto& slot = session.slots[slot_index];

  const DWORD wait = WaitForSingleObject(slot.event.get(), 0);
  if (wait == WAIT_TIMEOUT) {
    return std::nullopt;
  }
  if (wait != WAIT_OBJECT_0) {
    return std::unexpected(
        std::format("WaitForSingleObject(NVENC slot) failed: rc={} err={}", wait, GetLastError()));
  }

  NV_ENC_LOCK_BITSTREAM lock{};
  lock.version = NV_ENC_LOCK_BITSTREAM_VER;
  lock.outputBitstream = slot.bitstream;
  lock.doNotWait = 0;

  if (const auto status = session.api.nvEncLockBitstream(session.encoder, &lock);
      status != NV_ENC_SUCCESS) {
    return std::unexpected(format_status(session, "nvEncLockBitstream", status));
  }

  bool locked = true;
  auto release_slot = wil::scope_exit([&] {
    if (locked &&
        session.api.nvEncUnlockBitstream(session.encoder, slot.bitstream) == NV_ENC_SUCCESS) {
      locked = false;
    }
    if (!locked && slot.mapped &&
        session.api.nvEncUnmapInputResource(session.encoder, slot.mapped) == NV_ENC_SUCCESS) {
      slot.mapped = nullptr;
    }
    if (!locked && !slot.mapped) {
      slot.in_flight = false;
      if (!session.in_flight_order.empty() && session.in_flight_order.front() == slot_index) {
        session.in_flight_order.pop_front();
      }
    }
  });

  if (!lock.bitstreamBufferPtr || !lock.bitstreamSizeInBytes) {
    return std::unexpected("NVENC produced an empty bitstream buffer");
  }

  // 拷贝码流至独立内存样本，与 NVENC 缓冲及 D3D11 槽位生命周期彻底解耦
  wil::com_ptr<IMFMediaBuffer> buffer;
  HRESULT hr = MFCreateMemoryBuffer(lock.bitstreamSizeInBytes, buffer.put());
  if (FAILED(hr)) {
    return std::unexpected(utils::media::mft::hr_error("MFCreateMemoryBuffer(NVENC)", hr));
  }

  BYTE* dest = nullptr;
  hr = buffer->Lock(&dest, nullptr, nullptr);
  if (FAILED(hr)) {
    return std::unexpected(utils::media::mft::hr_error("IMFMediaBuffer::Lock(NVENC)", hr));
  }
  std::memcpy(dest, lock.bitstreamBufferPtr, lock.bitstreamSizeInBytes);
  hr = buffer->Unlock();
  if (FAILED(hr)) {
    return std::unexpected(utils::media::mft::hr_error("IMFMediaBuffer::Unlock(NVENC)", hr));
  }
  hr = buffer->SetCurrentLength(lock.bitstreamSizeInBytes);
  if (FAILED(hr)) {
    return std::unexpected(utils::media::mft::hr_error("IMFMediaBuffer::SetCurrentLength", hr));
  }

  wil::com_ptr<IMFSample> sample;
  hr = MFCreateSample(sample.put());
  if (FAILED(hr)) {
    return std::unexpected(utils::media::mft::hr_error("MFCreateSample(NVENC)", hr));
  }
  hr = sample->AddBuffer(buffer.get());
  if (FAILED(hr)) {
    return std::unexpected(utils::media::mft::hr_error("IMFSample::AddBuffer(NVENC)", hr));
  }
  hr = sample->SetSampleTime(static_cast<LONGLONG>(lock.outputTimeStamp));
  if (FAILED(hr)) {
    return std::unexpected(utils::media::mft::hr_error("IMFSample::SetSampleTime(NVENC)", hr));
  }
  hr = sample->SetSampleDuration(slot.duration > 0 ? slot.duration : 1);
  if (FAILED(hr)) {
    return std::unexpected(utils::media::mft::hr_error("IMFSample::SetSampleDuration(NVENC)", hr));
  }

  // 仅将可独立随机访问的 IDR 帧标记为 CleanPoint，避免普通 I 帧污染 MP4 stss 索引
  if (lock.pictureType == NV_ENC_PIC_TYPE_IDR) {
    hr = sample->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
    if (FAILED(hr)) {
      return std::unexpected(utils::media::mft::hr_error("Set CleanPoint(NVENC)", hr));
    }
  }
  if (slot.discontinuity) {
    hr = sample->SetUINT32(MFSampleExtension_Discontinuity, TRUE);
    if (FAILED(hr)) {
      return std::unexpected(utils::media::mft::hr_error("Set Discontinuity(NVENC)", hr));
    }
  }

  // 显式检查解锁与解除映射状态，确认真实释放后再归还槽位
  const auto unlock_status = session.api.nvEncUnlockBitstream(session.encoder, slot.bitstream);
  if (unlock_status != NV_ENC_SUCCESS) {
    return std::unexpected(format_status(session, "nvEncUnlockBitstream", unlock_status));
  }
  locked = false;

  const auto unmap_status = session.api.nvEncUnmapInputResource(session.encoder, slot.mapped);
  if (unmap_status != NV_ENC_SUCCESS) {
    return std::unexpected(format_status(session, "nvEncUnmapInputResource", unmap_status));
  }
  slot.mapped = nullptr;

  slot.in_flight = false;
  session.in_flight_order.pop_front();
  release_slot.release();

  const double hold_ms =
      std::chrono::duration<double, std::milli>(Clock::now() - slot.submitted_at).count();
  ++session.total_completed;
  session.max_hold_ms = std::max(session.max_hold_ms, hold_ms);

  auto packet = utils::media::mft::packet_from(std::move(sample));
  if (!packet) {
    return std::unexpected(packet.error());
  }

  return std::optional<CollectedFrame>(
      CollectedFrame{.packet = std::move(*packet), .hold_ms = hold_ms});
}

auto begin_drain(Session& session) -> std::expected<SubmitResult, std::string> {
  if (!session.encoder || session.eos_submitted) {
    return SubmitResult::Accepted;
  }

  session.eos_event.ResetEvent();

  NV_ENC_PIC_PARAMS eos{};
  eos.version = NV_ENC_PIC_PARAMS_VER;
  eos.encodePicFlags = NV_ENC_PIC_FLAG_EOS;
  eos.completionEvent = session.eos_event.get();

  const auto status = session.api.nvEncEncodePicture(session.encoder, &eos);
  if (status == NV_ENC_ERR_ENCODER_BUSY) {
    return SubmitResult::Busy;
  }
  if (status != NV_ENC_SUCCESS) {
    return std::unexpected(format_status(session, "nvEncEncodePicture(EOS)", status));
  }

  session.eos_submitted = true;
  return SubmitResult::Accepted;
}

auto is_drain_complete(Session& session) -> std::expected<bool, std::string> {
  if (!session.eos_submitted || !session.in_flight_order.empty()) {
    return false;
  }
  if (session.eos_completed) {
    return true;
  }

  const DWORD wait = WaitForSingleObject(session.eos_event.get(), 0);
  if (wait == WAIT_OBJECT_0) {
    session.eos_completed = true;
    return true;
  }
  if (wait == WAIT_TIMEOUT) {
    return false;
  }
  return std::unexpected(
      std::format("WaitForSingleObject(NVENC EOS) failed: rc={} err={}", wait, GetLastError()));
}

auto wait_handle(const Session& session) -> HANDLE {
  if (!session.in_flight_order.empty()) {
    return session.slots[session.in_flight_order.front()].event.get();
  }
  if (session.eos_submitted && !session.eos_completed && session.eos_event) {
    return session.eos_event.get();
  }
  return nullptr;
}

auto destroy(Session& session) -> void {
  if (session.encoder) {
    // 遵循 NVENC 异步资源生命周期：异常退出时先做有界排空（EOS + 回收在途输出并丢弃），
    // 避免在仍有编码进行中时直接 Unmap / Destroy；设备丢失或超时则立即中止等待进入清理。
    if (!session.in_flight_order.empty() || (session.eos_submitted && !session.eos_completed)) {
      const auto deadline = Clock::now() + std::chrono::seconds(2);
      auto remaining_ms = [&] -> DWORD {
        const auto now = Clock::now();
        if (now >= deadline) {
          return 0;
        }
        return static_cast<DWORD>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
      };

      auto drain_front_slot = [&] -> bool {
        if (session.in_flight_order.empty()) {
          return false;
        }
        const auto slot_index = session.in_flight_order.front();
        auto& slot = session.slots[slot_index];
        if (!slot.event || WaitForSingleObject(slot.event.get(), remaining_ms()) != WAIT_OBJECT_0) {
          return false;
        }
        NV_ENC_LOCK_BITSTREAM lock{};
        lock.version = NV_ENC_LOCK_BITSTREAM_VER;
        lock.outputBitstream = slot.bitstream;
        lock.doNotWait = 0;
        if (!session.api.nvEncLockBitstream ||
            session.api.nvEncLockBitstream(session.encoder, &lock) != NV_ENC_SUCCESS) {
          return false;
        }
        const bool unlocked =
            session.api.nvEncUnlockBitstream &&
            session.api.nvEncUnlockBitstream(session.encoder, slot.bitstream) == NV_ENC_SUCCESS;
        if (unlocked && slot.mapped && session.api.nvEncUnmapInputResource &&
            session.api.nvEncUnmapInputResource(session.encoder, slot.mapped) == NV_ENC_SUCCESS) {
          slot.mapped = nullptr;
        }
        if (!unlocked || slot.mapped) {
          return false;
        }
        slot.in_flight = false;
        session.in_flight_order.pop_front();
        return true;
      };

      while (!session.eos_submitted && session.eos_event_registered && session.eos_event &&
             session.api.nvEncEncodePicture) {
        auto eos = begin_drain(session);
        if (!eos) {
          break;
        }
        if (*eos == SubmitResult::Accepted) {
          break;
        }
        if (!drain_front_slot()) {
          break;
        }
      }

      while (!session.in_flight_order.empty() && drain_front_slot()) {
      }

      if (session.eos_submitted && !session.eos_completed && session.eos_event &&
          WaitForSingleObject(session.eos_event.get(), remaining_ms()) == WAIT_OBJECT_0) {
        session.eos_completed = true;
      }
    }

    if (session.eos_event_registered && session.eos_event &&
        session.api.nvEncUnregisterAsyncEvent) {
      NV_ENC_EVENT_PARAMS ev{};
      ev.version = NV_ENC_EVENT_PARAMS_VER;
      ev.completionEvent = session.eos_event.get();
      (void)session.api.nvEncUnregisterAsyncEvent(session.encoder, &ev);
    }
    session.eos_event_registered = false;
    session.eos_event.reset();

    for (auto& slot : session.slots) {
      if (slot.mapped && session.api.nvEncUnmapInputResource) {
        (void)session.api.nvEncUnmapInputResource(session.encoder, slot.mapped);
        slot.mapped = nullptr;
      }
      if (slot.event_registered && slot.event && session.api.nvEncUnregisterAsyncEvent) {
        NV_ENC_EVENT_PARAMS ev{};
        ev.version = NV_ENC_EVENT_PARAMS_VER;
        ev.completionEvent = slot.event.get();
        (void)session.api.nvEncUnregisterAsyncEvent(session.encoder, &ev);
      }
      slot.event_registered = false;
      slot.event.reset();

      if (slot.bitstream && session.api.nvEncDestroyBitstreamBuffer) {
        (void)session.api.nvEncDestroyBitstreamBuffer(session.encoder, slot.bitstream);
        slot.bitstream = nullptr;
      }
      if (slot.resource && session.api.nvEncUnregisterResource) {
        (void)session.api.nvEncUnregisterResource(session.encoder, slot.resource);
        slot.resource = nullptr;
      }
      slot.in_flight = false;
    }

    if (session.api.nvEncDestroyEncoder) {
      (void)session.api.nvEncDestroyEncoder(session.encoder);
    }
    session.encoder = nullptr;
  } else {
    session.eos_event_registered = false;
    session.eos_event.reset();
    for (auto& slot : session.slots) {
      slot.event_registered = false;
      slot.event.reset();
    }
  }

  session.slots.clear();
  session.in_flight_order.clear();
  session.sequence_header.clear();
  session.eos_submitted = false;
  session.eos_completed = false;
  session.api = {};
  session.module.reset();
}

}  // namespace utils::media::nvenc
