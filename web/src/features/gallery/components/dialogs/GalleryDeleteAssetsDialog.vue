<script setup lang="ts">
import { computed } from 'vue'
import { useI18n } from '@/composables/useI18n'
import { useGalleryAssetActions } from '../../composables'
import { useGalleryStore } from '../../store'
import { Button } from '@/components/ui/button'
import {
  AlertDialog,
  AlertDialogContent,
  AlertDialogDescription,
  AlertDialogFooter,
  AlertDialogHeader,
  AlertDialogTitle,
} from '@/components/ui/alert-dialog'

const { t } = useI18n()
const assetActions = useGalleryAssetActions()
const store = useGalleryStore()

const content = computed(() => {
  const confirmation = store.deletion.confirmation
  if (!confirmation) return null

  const { mode, permanentCount, recycleBinCount, unknownCount } = confirmation
  let kind = 'recycleBin'
  let params: Record<string, number> = { count: recycleBinCount }
  let confirm = 'confirmRecycleBin'

  if (mode === 'permanent') {
    kind = 'permanent'
    params = { count: permanentCount }
    confirm = 'confirmPermanent'
  } else if (unknownCount > 0) {
    kind = 'unknown'
    params = { count: unknownCount }
    confirm = 'confirmUnknown'
  } else if (permanentCount > 0) {
    kind = recycleBinCount > 0 ? 'mixed' : 'network'
    params = { count: permanentCount, permanent: permanentCount, recycled: recycleBinCount }
    confirm = 'confirmPermanent'
  }

  return {
    title: t('gallery.dialogs.delete.' + kind + 'Title'),
    description: t('gallery.dialogs.delete.' + kind + 'Description', params),
    confirmLabel: t('gallery.dialogs.delete.' + confirm),
  }
})

function handleOpenChange(open: boolean) {
  if (!open && !store.deletion.pending) store.deletion.confirmation = null
}
</script>

<template>
  <AlertDialog :open="store.deletion.confirmation !== null" @update:open="handleOpenChange">
    <AlertDialogContent>
      <AlertDialogHeader>
        <AlertDialogTitle>{{ content?.title }}</AlertDialogTitle>
        <AlertDialogDescription>{{ content?.description }}</AlertDialogDescription>
      </AlertDialogHeader>
      <AlertDialogFooter>
        <Button
          variant="outline"
          :disabled="store.deletion.pending"
          @click="handleOpenChange(false)"
        >
          {{ t('gallery.dialogs.delete.cancel') }}
        </Button>
        <Button
          variant="destructive"
          :disabled="store.deletion.pending"
          @click="assetActions.confirmDeleteAssets()"
        >
          {{ content?.confirmLabel }}
        </Button>
      </AlertDialogFooter>
    </AlertDialogContent>
  </AlertDialog>
</template>
