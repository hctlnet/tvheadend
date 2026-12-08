<tvh_include>inc/stream_contents</tvh_include>

---

## Overview

Instant zapping keeps chosen DVB muxes tuned in the background and holds the
last seconds of their whole transport stream in RAM, in a ring buffer in
front of the input processing. A service started on such a *warm* mux does
not wait for the next PAT, PMT, ECM and keyframe: it gets the buffered
seconds at once, through the same demultiplexing and descrambling as live
data, and plays within a fraction of a second.

---

## How it works

* **Warm muxes**: the muxes with *Prebuffer (instant zapping)* enabled
  (Configuration → DVB Inputs → Muxes), at most *Maximum warm muxes* of
  them, each get a full mux subscription with the *Warm mux weight*. Such a
  mux stays tuned while a tuner is free; viewers and recordings always win,
  and the warm mux comes back when a tuner is free again. A mux marked
  beyond the limit is not kept warm as such; once watched it is kept as a
  recently used mux. A sub-mux that is unpacked from its transponder is
  never kept warm itself - mark the transponder; an input stream that is
  tuned directly (a stream of a multistream transponder) is a mux of its
  own and can be marked.

* **Only while a client streams**: muxes are kept warm - prebuffer and
  recently used ones - only while a client streams (HTSP, HTTP, SAT>IP; a
  recording, a scan or an EPG grab alone does not count), and for 30 s
  after the last one stopped, so that a zap keeps them. Without a client no
  tuner is held for instant zapping; the muxes last watched stay known and
  are kept warm again as soon as a client streams.

* **Backlog**: a service, table or CA client that starts on a warm mux gets
  the last *Buffer (seconds)* of its PIDs first, then the live data. A
  scrambled service starts at the first ECM in the backlog, so that every
  packet it gets has its key. No backlog goes to a subscription of raw
  PIDs or of the whole mux (SAT>IP clients and the services they play,
  `/stream/mux`), nor to the PIDs a running service adds: they start live.
  A table gets at most 1 MB of it, and a CA client gets the ECMs of the
  backlog once per PID after the start of a service, from the last 6 s.

* **PMTs**: while a mux has a ring buffer, the stored PMTs of all its
  services are kept current (tvh reads PMTs only of running services
  otherwise). A service started there does not restart its streams for a
  PMT that changed since (an audio track came or went) right after its
  backlog.

* **Recently used muxes**: with *Recently used muxes kept warm* above 0
  (at most 16), the muxes last watched stay tuned with a ring buffer as
  well (with the lower *Recently used mux weight*), so zapping back starts
  from the buffer. A scan asked for by a user and the first scan of a mux
  count like watching it: the transponder stays tuned for the scans of its
  sub-muxes and for the first look at what was found (not the idle scan).
  Of a scan of many muxes - a forced scan of a network, the muxes a NIT
  brought - only the last one counts: a scan counts while no other mux of
  its network waits for its scan.

* **Sub-muxes**: a service on a sub-mux counts for the mux that is tuned
  for it - its transponder, or the input stream tuned directly. A
  transponder whose stream only its sub-muxes take (tuned for BBFrames, a
  window of an SDR) stays tuned without a ring buffer: services of its
  sub-muxes start live.

* **Dish with a rotor**: keeping a mux warm never moves a dish. A prebuffer
  or recently used mux behind a rotor stays warm while the dish stands at
  its position; once the dish has gone elsewhere it is tried again now and
  then and comes back when the dish is there again.

* **Live start**: a client should not play from the start of the backlog,
  seconds behind live. Profiles with *Instant zapping: start live* (Stream
  Profiles) pass the stream on from the newest keyframe at least *Live start
  behind live* behind live; audio starts there too, teletext comes whole.
  The start is held for that for 4 s at most (a scrambled service waits
  for its key in that time). A start that finds no keyframe by then, and
  one of a service that is passed on scrambled, gets the newest 4 MB of
  the backlog. Recordings are not filtered by the live start, they get the
  whole backlog; a recording that follows the EPG running state still
  drops its first 2 s when that state is not known by then.

* **ECM prefetch**: for the ECM PIDs listed at a warm mux (*ECM prefetch
  PIDs*, at most 16 per mux) every new ECM goes to a camd35 (UDP) server,
  and the answer is not used: the keys of these services are in the server's
  cache when they start. An ECM longer than 988 bytes is not sent.

---

## Notes

* Each warm mux needs a tuner and RAM: the ring is sized for the bitrate of
  the mux from its tuning parameters (at most *Maximum mux bitrate*), about
  12 MB per second of buffer for a 80 Mbit/s mux.

* The backlog of a scrambled service must not hold two key changes: it is
  6 s at most, whatever the buffer (key periods of 7 s and more, e.g. HD+
  and Sky). For pay TV with a shorter key period keep the buffer below it.

* The *Warm mux weight* decides what else may take a warm tuner, what has
  a higher weight does: up to 3 the OTA EPG grabber (4), up to 4 also
  initial scans (5), up to 5 (the default) also user scans (6), up to 6
  also the service mapper (7); from 7 on only viewers and recordings. Keep
  a tuner free of warm muxes for the EPG grabber, or lower the weight.

* The ring is sized when its mux starts: a larger buffer or bitrate applies
  to muxes started afterwards; a smaller buffer shortens the backlog at
  once.

---

## Buttons

<tvh_include>inc/buttons</tvh_include>

---
