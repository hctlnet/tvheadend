// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * useVariantServiceSearch — the service search of the regional variants
 * dialog. It looks up services by a part of their name
 * (`channel/variants/services`) so that they can be added to a group by
 * hand. The request is sent shortly after the user has stopped typing.
 */
import { onBeforeUnmount, ref, shallowRef, watch } from 'vue'
import { apiCall } from '@/api/client'
import type { ProposalService } from './channelVariants'

const SEARCH_MIN = 2
const SEARCH_DELAY = 300

export function useVariantServiceSearch(o: {
  /* the channel name of the group on display, undefined if there is none */
  name: () => string | undefined
  /* called when a search request fails */
  onError: (e: unknown) => void
  /* called when a search request has been answered */
  onFound: () => void
}) {
  const text = ref('')
  const found = ref<ProposalService[]>([])
  const more = ref(false)
  const searching = ref(false)
  /* the text the result on display belongs to, empty before the first answer */
  const searched = shallowRef('')
  /* counts the searches, so that a late answer to an earlier one is dropped */
  let searches = 0
  let timer: ReturnType<typeof setTimeout> | undefined

  /* Drop the result and any search that is pending or under way. */
  function clear(): void {
    clearTimeout(timer)
    searches++
    found.value = []
    more.value = false
    searching.value = false
    searched.value = ''
  }

  async function search(): Promise<void> {
    const name = o.name()
    const part = text.value.trim()
    if (name === undefined || part.length < SEARCH_MIN) return
    const mine = ++searches
    searching.value = true
    try {
      const r = await apiCall<{ entries?: ProposalService[]; more?: boolean | number }>(
        'channel/variants/services',
        { text: part, name: name.trim() }
      )
      if (mine !== searches) return
      found.value = (r.entries ?? []).map((s) => ({ ...s, channels: s.channels ?? [] }))
      more.value = !!r.more
      searched.value = part
      o.onFound()
    } catch (e) {
      if (mine === searches) o.onError(e)
    } finally {
      if (mine === searches) searching.value = false
    }
  }

  /* The previous result stays on display until the new answer arrives. */
  watch(text, () => {
    clearTimeout(timer)
    searches++
    if (text.value.trim().length < SEARCH_MIN) clear()
    else timer = setTimeout(() => void search(), SEARCH_DELAY)
  })
  onBeforeUnmount(clear)

  /* Clear the input as well: for another group, and when the dialog closes. */
  function reset(): void {
    text.value = ''
    clear()
  }

  return { text, found, more, searching, searched, reset }
}
