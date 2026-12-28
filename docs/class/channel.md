<tvh_include>inc/channels_contents</tvh_include>

---

## Overview

This tab lists all defined channels.

!['Channel lists'](static/img/doc/channel/channels_tab.png)

You can play a stream by clicking the play icon. This will automatically launch an appropriate player, otherwise you will need to manually open the playlist to start watching (normally a double-click on the downloaded file).
Note, the links don't link to the actual stream but to a playlist for use with media players such as VLC. If you'd prefer to receive the raw stream instead, you can do so by removing the /play/ path from the URL - see URL Syntax for more info.

---

## Buttons

<tvh_include>inc/buttons</tvh_include>

---

## Regional Variants

Some broadcasters send the same programme as several services that differ
only for a few regional programmes a day (for example ORF 2 for each
Austrian state, or the third programmes of the ARD). These can be one
channel, with the variant to choose in the client like an audio track.

*Map services → Regional variants…* (new web interface) proposes the groups:
services of one mux with the same video and audio PIDs. Select a group,
correct the names of the variants and apply it. The services get into one
channel, each with the name of its variant (field *Regional variant* of the
service). Services with the same name are sources of the same variant, like
SD and HD, or two satellites.

The proposals compare the PIDs last seen. While a regional programme is on
air they may differ, so look for new groups outside of these times. What is
applied stays.

A service that is not proposed for a group (it is in another mux or network,
or has other PIDs) can be added by hand: select the group, search the service
by a part of its name under *Add a service* and add it. It gets the name of
its variant like the others; with the name of a variant the group has
already, it is another source of that one. Once applied, the group shows it
with the proposed services.

Channels that have their variants already are listed if *Channels with
variants too* is selected. They are shown as they are now: a service without
a tick is not in the channel. To take a service out of the channel again,
remove its tick and apply the group.

* The **default variant** (field of the channel) is played when the client
asks for none, and the EPG of the channel is that of this variant.
* If no service of the wanted variant can be started, the default variant is
played, then any other. The client is told which one it got.
* A recording takes another variant only where the EPG tells that all
variants show the same programme at its time; the log tells it, and the
entry shows the *Recorded variant*. Where one variant shows a programme of
its own (or nothing is known), the recording waits for its variant, as it
would for a channel.
* A variant that gets another name keeps its EPG, and timers and autorecs
for it follow. Timers and autorecs of a channel whose services become
variants of another channel move to that channel.
* The programmes of the other variants that differ from the default are
shown in the details of an event (*In other regions*) and can be recorded
there.
* Recordings, timers and autorecs have a *Regional variant* too. An autorec
with a variant searches the programmes of this variant.
* Streams by URL take the variant as a parameter:
`/stream/channel/<uuid>?variant=Tirol`.
