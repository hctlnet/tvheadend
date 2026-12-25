// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * The regional variants of channels: the groups of services the server
 * proposes (`channel/variants/proposals`), as they are edited in the dialog,
 * and what is sent to make channels of them (`channel/variants/apply`).
 */

export interface ProposalService {
  uuid: string
  name: string
  sid: number
  mux: string
  network?: string
  variant: string
  channels: { uuid: string; name: string }[]
}

export interface Proposal {
  /* the name of the channel that has one of the services, or their common one */
  name: string
  /* the channel has no name of its own, it shows that of a service */
  autoname?: boolean | number
  /* some of the services are variants of the channel already */
  has_variants?: boolean | number
  /* what the names of the services have in common */
  common_name: string
  network: string
  /* the names have enough in common; without, only the streams are the same */
  sure: boolean | number
  /* a channel has them all as variants already */
  done: boolean | number
  /* the channel that has one of them */
  channel?: string
  default: string
  services: ProposalService[]
}

export interface GroupService extends ProposalService {
  use: boolean
  /* put into the group by hand, not applied yet */
  added?: boolean
}

export interface Group {
  id: string
  network: string
  sure: boolean
  done: boolean
  picked: boolean
  name: string
  /* '' a new channel */
  channel: string
  channels: { uuid: string; name: string }[]
  /* the service whose variant is the default: by the service, so the default
   * stays the same one while its name is typed */
  defaultService: string
  services: GroupService[]
  /* what can be edited, as it was loaded (see isEdited) */
  origin: string
  /* The names it was loaded with. The search uses them as well, so the group
   * stays in the list while its name is being changed. */
  loadedNames: string[]
}

export interface ApplyConf {
  channel: string
  name: string
  default: string
  move: boolean
  remove_empty: boolean
  services: { uuid: string; variant: string }[]
  /* services that are to leave the channel */
  remove: string[]
}

/* The channels that have some of the services, each once */
function channelsOf(services: ProposalService[]): { uuid: string; name: string }[] {
  const seen = new Map<string, { uuid: string; name: string }>()
  for (const s of services) for (const c of s.channels ?? []) seen.set(c.uuid, c)
  return [...seen.values()]
}

/* Is the service in the channel that is selected for the group? */
export function inChannel(g: Pick<Group, 'channel'>, s: ProposalService): boolean {
  return g.channel !== '' && s.channels.some((c) => c.uuid === g.channel)
}

/* A channel keeps its name if it has its variants already or if the user has
 * named it, which means that its name is not that of one of the services.
 * Otherwise the common name of the services is suggested. */
function nameOf(p: Proposal): string {
  const given = !p.autoname && !p.services.some((s) => s.name === p.name)
  if (p.channel && (p.has_variants || given)) return p.name
  return p.common_name || p.name
}

function editState(g: Omit<Group, 'origin' | 'loadedNames'>): string {
  return JSON.stringify([
    g.name,
    g.channel,
    g.defaultService,
    g.picked,
    g.services.map((s) => [s.use, s.variant]),
  ])
}

export function groupOf(p: Proposal): Group {
  const channel = p.channel ?? ''
  const services = p.services.map((s) => ({ ...s, channels: s.channels ?? [] }))
  const g = {
    id: p.services.map((s) => s.uuid).join(),
    network: p.network,
    sure: !!p.sure,
    done: !!p.done,
    picked: false,
    name: nameOf(p),
    channel,
    channels: channelsOf(p.services),
    defaultService: (p.services.find((s) => s.variant === p.default) ?? p.services[0])?.uuid ?? '',
    /* By default, all services become variants. A channel that has variants
     * already is shown as it is instead: a service that is not in it is only
     * offered, because it may have been removed on purpose. */
    services: services.map((s) => ({ ...s, use: !p.has_variants || inChannel({ channel }, s) })),
  }
  return { ...g, origin: editState(g), loadedNames: [p.name, p.common_name] }
}

/* Was something of the group typed, ticked or chosen since it was loaded? */
export function isEdited(g: Group): boolean {
  return editState(g) !== g.origin
}

/* What was typed, ticked and chosen in the group as it was, in the group as
 * the server has it now */
function withEdits(fresh: Group, old: Group): Group {
  const was = new Map(old.services.map((s) => [s.uuid, s]))
  const now = new Set(fresh.services.map((s) => s.uuid))
  const services = [
    ...fresh.services.map((s) => {
      const o = was.get(s.uuid)
      return o ? { ...s, use: o.use, variant: o.variant } : s
    }),
    /* (those added by hand are not of the server's group) */
    ...old.services.filter((s) => s.added && !now.has(s.uuid)),
  ]
  const channels = channelsOf(services)
  const channel =
    old.channel === '' || channels.some((c) => c.uuid === old.channel) ? old.channel : fresh.channel
  return {
    ...fresh,
    picked: old.picked,
    name: old.name,
    channel,
    channels,
    defaultService: old.defaultService,
    services,
  }
}

/* The groups after a new load: one that was edited and not applied keeps
 * what was edited, the others are the new ones. Groups with the same services
 * are the same group. If the server has added or removed services, the edits go
 * to the new group that has most of the old ones. lost receives the names of the
 * groups for which there is no such group. */
export function keepEdits(
  fresh: Group[],
  old: Group[],
  applied: ReadonlySet<string>,
  lost: string[] = []
): Group[] {
  const edited = old.filter((g) => !applied.has(g.id) && isEdited(g))
  const ids = new Set(fresh.map((g) => g.id))
  const into = new Map(edited.filter((g) => ids.has(g.id)).map((g) => [g.id, g]))
  for (const g of edited) {
    if (ids.has(g.id)) continue
    const own = g.services.filter((s) => !s.added)
    const free = fresh.filter((f) => !into.has(f.id) && commonServices(f, own) * 2 > own.length)
    const id = sameGroup(free, g)
    if (id) into.set(id, g)
    else lost.push(g.name)
  }
  return fresh.map((g) => {
    const o = into.get(g.id)
    return o ? withEdits(g, o) : g
  })
}

/* A service that was found by its name becomes one of the group. Its
 * channels can be chosen as the one of the group like those of the others */
export function addService(g: Group, s: ProposalService): void {
  if (g.services.some((o) => o.uuid === s.uuid)) return
  g.services.push({ ...s, channels: s.channels ?? [], use: true, added: true })
  g.channels = channelsOf(g.services)
}

/* Take a service that was added by hand out again */
export function removeService(g: Group, uuid: string): void {
  const i = g.services.findIndex((s) => s.uuid === uuid && s.added)
  if (i < 0) return
  g.services.splice(i, 1)
  g.channels = channelsOf(g.services)
  /* (the channel that only this one was in cannot be the one of the group) */
  if (g.channel !== '' && !g.channels.some((c) => c.uuid === g.channel))
    g.channel = g.channels[0]?.uuid ?? ''
  if (g.defaultService === uuid) g.defaultService = g.services.find((s) => s.use)?.uuid ?? ''
}

/* How many of these services the group has */
function commonServices(g: Group, services: ProposalService[]): number {
  const have = new Set(g.services.map((s) => s.uuid))
  return services.filter((s) => have.has(s.uuid)).length
}

/* The group of a new load that the one shown before has become: its id is
 * another one when the server has more services for it (those that were
 * added by hand and applied). '' when none has a service of it.
 * If the services of two groups are in the same channel, both groups contain all
 * of them and start with their own. The one that starts with a service of the old
 * group is then preferred. */
export function sameGroup(fresh: Group[], old: Group): string {
  let best = ''
  let max = 0
  for (const g of fresh) {
    const first = old.services.some((s) => s.uuid === g.services[0]?.uuid)
    const n = commonServices(g, old.services) + (first ? 0.5 : 0)
    if (n > max) {
      max = n
      best = g.id
    }
  }
  return best
}

/* The name of the default variant: that of its service, '' if that one is
 * not used */
export function defaultName(g: Group): string {
  const s = g.services.find((o) => o.uuid === g.defaultService)
  return s?.use ? s.variant.trim() : ''
}

/* Choose the default by its name: the first service used that has it */
export function setDefault(g: Group, name: string): void {
  const s = g.services.find((o) => o.use && o.variant.trim() === name.trim())
  if (s) g.defaultService = s.uuid
}

/* The names of the variants, each once: several services of one name are
 * sources of the same variant (SD and HD, two satellites) */
export function variantNames(g: Group): string[] {
  const names = g.services.filter((s) => s.use).map((s) => s.variant.trim())
  return [...new Set(names.filter((n) => n !== ''))]
}

export type GroupProblem = '' | 'name' | 'variant' | 'single' | 'default'

/* Why no channel can be made of the group as it is */
export function groupProblem(g: Group): GroupProblem {
  if (g.name.trim() === '') return 'name'
  if (g.services.some((s) => s.use && s.variant.trim() === '')) return 'variant'
  const names = variantNames(g)
  if (names.length < 2) return 'single'
  if (!names.includes(defaultName(g))) return 'default'
  return ''
}

export function applyConf(g: Group, move: boolean, removeEmpty: boolean): ApplyConf {
  return {
    channel: g.channel,
    name: g.name.trim(),
    default: defaultName(g),
    move,
    remove_empty: move && removeEmpty,
    services: g.services
      .filter((s) => s.use)
      .map((s) => ({ uuid: s.uuid, variant: s.variant.trim() })),
    remove: g.services.filter((s) => !s.use && inChannel(g, s)).map((s) => s.uuid),
  }
}

export interface GroupFilter {
  text: string
  network: string
  unsure: boolean
  done: boolean
}

export function shownGroups(groups: Group[], f: GroupFilter): Group[] {
  const text = f.text.trim().toLowerCase()
  return groups.filter(
    (g) =>
      (f.unsure || g.sure) &&
      (f.done || !g.done) &&
      (f.network === '' || g.network === f.network) &&
      (text === '' ||
        [g.name, ...g.loadedNames, ...g.services.map((s) => s.name)].some((n) =>
          n.toLowerCase().includes(text)
        ))
  )
}
