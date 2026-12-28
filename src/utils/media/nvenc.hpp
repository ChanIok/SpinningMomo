#pragma once

#include "vendor/std.hpp"

#include "vendor/nvenc.hpp"
#include "vendor/wil.hpp"
#include "vendor/windows/d3d11.hpp"
#include "vendor/windows/dxgi.hpp"

#include "utils/media/mft.hpp"

namespace utils::media::nvenc {

enum class Codec {
  H264,
  H265,
};

enum class RateControl {
  CBR,
  VBR,
  ConstQP,
};

struct EncodeConfig {
  Codec codec = Codec::H264;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t fps = 60;
  bool enable_hdr = false;
  RateControl rate_control = RateControl::VBR;
  std::uint32_t bitrate = 80'000'000;
  std::uint32_t quality = 80;
  std::uint32_t qp = 23;
};

enum class OpenFailureKind {
  Unsupported,
  Failed,
};

struct OpenError {
  OpenFailureKind kind = OpenFailureKind::Failed;
  std::string message;
};

enum class SubmitResult {
  Accepted,
  Busy,
};

struct Slot {
  NV_ENC_REGISTERED_PTR resource = nullptr;
  NV_ENC_INPUT_PTR mapped = nullptr;
  NV_ENC_OUTPUT_PTR bitstream = nullptr;
  wil::unique_event_nothrow event;
  bool event_registered = false;
  bool in_flight = false;
  LONGLONG pts = 0;
  LONGLONG duration = 0;
  bool discontinuity = false;
  std::chrono::steady_clock::time_point submitted_at{};
};

struct CollectedFrame {
  utils::media::mft::Packet packet;
  double hold_ms = 0.0;
};

struct Session {
  wil::unique_hmodule module;
  NV_ENCODE_API_FUNCTION_LIST api{};
  void* encoder = nullptr;
  NV_ENC_BUFFER_FORMAT buffer_format = NV_ENC_BUFFER_FORMAT_NV12;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::vector<Slot> slots;
  std::deque<std::size_t> in_flight_order;
  wil::unique_event_nothrow eos_event;
  bool eos_event_registered = false;
  bool eos_submitted = false;
  bool eos_completed = false;
  std::vector<std::uint8_t> sequence_header;
  std::string summary;
  std::uint32_t driver_api_major = 0;
  std::uint32_t driver_api_minor = 0;
  std::uint32_t peak_in_flight = 0;
  std::uint64_t total_completed = 0;
  double max_hold_ms = 0.0;

  Session() = default;
  ~Session();
  Session(Session&& other) noexcept;
  auto operator=(Session&& other) noexcept -> Session&;
  Session(const Session&) = delete;
  auto operator=(const Session&) -> Session& = delete;
};

// 将 0-100 的质量设置线性映射到 NVENC 8.8 定点 CQ（17.0-47.0），对齐旧 MFT 体感并避免
// 0（自动）与满档体积暴涨
auto map_vbr_quality_to_cq_fixed88(std::uint32_t quality) -> std::pair<std::uint8_t, std::uint8_t>;

// 基于已创建的 D3D11 设备打开原生异步 NVENC 会话，并完成能力探测、参数集提取与输入槽注册
auto open(ID3D11Device* device, const DXGI_ADAPTER_DESC& adapter_desc, const EncodeConfig& config,
          std::span<ID3D11Texture2D* const> input_textures) -> std::expected<Session, OpenError>;

// 返回首个空闲输入槽索引；全部在途时返回 std::nullopt
auto find_free_slot(const Session& session) -> std::optional<std::uint32_t>;

// 当前在途槽位数量
auto in_flight_count(const Session& session) -> std::uint32_t;

// 映射并异步提交指定槽位的已转换 D3D11 纹理
auto submit_slot(Session& session, std::uint32_t slot_index, LONGLONG pts, LONGLONG duration,
                 bool discontinuity) -> std::expected<SubmitResult, std::string>;

// 非阻塞检查队首在途槽位；编码完成后拷贝为独立 IMFSample 并归还槽位
auto try_collect(Session& session) -> std::expected<std::optional<CollectedFrame>, std::string>;

// 提交使用独立完成事件的异步 EOS，触发排空；编码器暂忙时返回 Busy 由调用方继续回收后重试
auto begin_drain(Session& session) -> std::expected<SubmitResult, std::string>;

// 检查所有在途帧已回收且独立 EOS 事件已置位
auto is_drain_complete(Session& session) -> std::expected<bool, std::string>;

// 返回当前最需要等待的异步事件句柄（队首在途槽位事件，或排空阶段的 EOS 事件）
auto wait_handle(const Session& session) -> HANDLE;

// 按逆序安全释放全部 NVENC 资源；可重复调用
auto destroy(Session& session) -> void;

}  // namespace utils::media::nvenc
