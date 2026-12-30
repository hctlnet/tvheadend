tvheadend-ng
============

tvheadend-ng is a line of [Tvheadend](https://github.com/tvheadend/tvheadend),
the TV streaming server and digital video recorder for Linux. It follows
upstream `master` and adds one thing above all: what a transponder carries
inside it becomes a **sub-mux** of that transponder, with services, scan, EPG
and channels of its own. That covers the input streams of a multistream
carrier, DAB ensembles, T2-MI streams and the IP streams of MPE and GSE.
Around this it adds radio from software defined radios, support for the
Neumo DVB driver, instant zapping, a [remote control](#remote-control-for-tvf)
for the TV as a web app, and a number of smaller changes.

Everything else works as in Tvheadend, and the
[Tvheadend documentation](https://docs.tvheadend.org) applies. This README
describes what is different.

Sub-muxes
---------

A DAB ensemble, a T2-MI stream and an input stream of a multistream
transponder have one thing in common: they are carried inside a transponder
and have no tuning of their own. In tvheadend-ng each of them is a sub-mux of
the mux that carries it.

- A sub-mux is a mux like any other, with services, scan, EPG and channels.
  Everything after the mux works unchanged: descrambling, recording,
  streaming, instant zapping.
- The tuning stays in one place. When the NIT, a blindscan or the user
  changes the transponder, its sub-muxes follow.
- A sub-mux takes its data from its parent the way a client does. One tuner
  serves the parent and all its sub-muxes together, sub-muxes can be nested
  (a transponder, an input stream in it, a DAB ensemble in that), and they
  work on every input that delivers the parent.

What leads from the parent to the transport stream of a sub-mux is a
**chain** of stages of [tvh-decap](https://github.com/hctlnet/tvh-decap), for
example `bbf-ts stream=5 / t2mi pid=4096 / bbf-ts stream=0` for a T2-MI
stream inside an input stream. When a mux is scanned, the probes of all
stages look at it. What they find is opened and looked at again, until a
transport stream comes out: that is a sub-mux, and its chain is the way it
was found. A known sub-mux is found again, and a new one is made and
scanned. A chain can also be entered by hand (*Add sub-mux* in the mux
tree).

The stages of tvh-decap find:

| Carried in a transponder | Becomes |
| --- | --- |
| input streams of a multistream DVB-S2/S2X transponder; a TS in generic BBFrames | a sub-mux per input stream |
| GSE streams (GSE-HEM too), and IP in the MPE sections of a PID | the IP streams in them, as below |
| a TS in UDP multicast: plain, in RTP, or behind a header of the sender | a sub-mux |
| MPEG audio or AAC in RTP, with RDS from UECP | a sub-mux with a radio service, named by the SAP announcements of the sender where it has them |
| H.264 and Opus in RTP, video and audio on ports of one multicast group | a sub-mux with one service, the audio as AAC-LC |
| DAB ensembles as EDI, ETI-NA or TS NI | a sub-mux per ensemble, with its radio services and their logos; the RDS stream of a service has its dynamic label, its slideshow and its traffic announcements |
| DVB-NIP (HLS or MPEG-DASH over FLUTE) | a sub-mux per service, with its name, logo and EIT schedule; the carriers its network information file describes become muxes, as those of a NIT do |
| T2-MI | a sub-mux per PLP |
| a TS piped in a PID (data piping), also descrambled with a given BISS-1 key | a sub-mux |
| a format only its maker's software decodes, such as MicroMPX | a sub-mux made by an external command |

The stages that read BBFrames need a tuner that delivers them, which the
Neumo driver does (see below). Two network options let a scan look further:
*Find PMTs missing in PAT* and *Find TS in scrambled streams*. Logos that a
stream sends (DAB, DVB-NIP) become channel icons.

Which streams were tested, with their transponders and chains: the DAB
ensembles in
[libdvbdab docs/tested-muxes.md](https://github.com/hctlnet/libdvbdab/blob/main/docs/tested-muxes.md)
(by satellite and from the air), the other kinds in
[tvh-decap docs/tested-streams.md](https://github.com/hctlnet/tvh-decap/blob/main/docs/tested-streams.md).

Upstream Tvheadend does not know sub-muxes; see
[Going back to upstream Tvheadend](#going-back-to-upstream-tvheadend).

The mux tree
------------

Muxes with a hierarchy do not fit a flat list. *Configuration → DVB Inputs →
Tree* shows the networks, their transponders with the tuning, the sub-muxes
carried in them, and the services of each mux.

- A row can be scanned and played, and a scan of a transponder scans what is
  in it.
- The PID or address of a sub-mux is edited in its cell.
- A filter finds muxes and services.
- If a transponder carries nothing but a single GSE stream, its row says so
  and shows what the last scan found in that stream.

The tabs *Networks*, *Muxes* and *Services* keep their lists.

Live PID view
-------------

The *PIDs* button in the row of a mux or sub-mux opens a live view of its
transport stream:

- A tree built from the tables of the mux: the PAT with its programmes
  (PMT PID, name and streams), the CAT with its EMM PIDs, the other tables,
  PIDs that no table references, and null packets. Every row shows its
  bitrate and its share of the mux. A second view lists all PIDs in a flat
  table.
- Decoded tables: NIT and BAT with their descriptors, SDT, EIT
  present/following, TDT and TOT.
- Nested streams: whatever the sub-mux stages find inside the mux is listed
  under the PID that carries it. A nested transport stream is unpacked
  while its row is expanded and shows its own tree. This also works behind
  the descrambler if Tvheadend has the key. A carrier that is read as
  BBFrames shows its input streams.
- A service can be played from its row or downloaded as a raw stream: its
  PIDs as they are broadcast, with a PAT, SDT and EIT reduced to that
  service. A single PID can be downloaded as well.

The view tunes the mux with the weight of a user-initiated scan, so it never
takes a tuner away from a viewer. It does not move a dish on its own: if the
mux can only be received by moving one, it asks for confirmation first.

Capture files
-------------

The data that a mux carries below its transport stream can be downloaded as
a capture file (pcap) for a packet analyser such as Wireshark, either through
a link in the live PID view (a few seconds) or by URL:

    /stream/mux/<uuid>?pcap=<chain>&secs=<seconds>

- A chain that ends in IP datagrams returns those datagrams. It uses the
  same syntax as the chain of a sub-mux (`mpe pid=102`, `gse`,
  `bbf-ts / mpe pid=512`). `only=multicast` drops unicast datagrams.
- A chain that ends in `frames` returns the baseband frames, each wrapped in
  a synthetic UDP datagram: `frames`, `frames stream=<n>` for one input
  stream, `t2mi pid=4096 / frames`. Wireshark decodes them as DVB-S2
  baseband frames once its `dvb_s2_udp` heuristic is enabled.

Without `secs` the capture runs until the client disconnects, so it can be
piped into Wireshark as a live capture. Captures require admin rights,
because the chain can open any stage.

Radio from the air
------------------

Software defined radios are an input like a tuner:

- RTL-SDR sticks at this computer, through librtlsdr;
- sticks that an `rtl_tcp` server serves on another computer (*RTL-TCP
  servers* in the general configuration).

An *SDR Network* is scanned like any other. With its options *Search DAB*,
*Search FM* and *Search AM*, the scan tunes the radio to windows of the
spectrum, and the receivers of
[tvh-decap-air](https://github.com/hctlnet/tvh-decap-air) find the DAB
ensembles, the FM stations (with RDS) and the AM stations in them. The
stations of one window are received at the same time, with one stick.

The Neumo driver
----------------

With a DVB-S2 card driven by the
[Neumo driver](https://github.com/deeptho/neumo-drivers), tvheadend-ng uses
what the driver offers beyond the standard Linux DVB API. It was developed
with a TBS 6909X and with [our branch of the driver](https://github.com/hctlnet/neumo-drivers),
which has the fixes this work needed.

- **Several RF inputs:** each tuner of the card can use each of its RF inputs.
  Every input is a frontend with its own satellite configuration, and tuners
  share an input (one master, the others slaves; Unicable too).
- **Multistream transponders at once:** one tuner delivers the BBFrames of a
  whole transponder. The input streams and GSE streams in it are sub-muxes,
  and their services play at the same time.
- **Blindscan:** the spectrum of a DVB-S network, the carriers in it next to
  the known transponders, and a tune at a carrier that takes its parameters
  from the demodulator, from a dialog in the mux tree. Blind tuning also
  serves the normal scan and narrow carriers. A known transponder that no
  longer locks can be deleted or set to ignored from that dialog.
- **Live view:** sweeps one window of the spectrum continuously, as an aid
  for aligning a dish by hand. It shows the level of a carrier above the
  noise floor, a max-hold trace, the curve from the last blindscan, and the
  C/N reported by a second tuner that locks to the carrier at the same time.
  Through Unicable the window is at most 45 MHz wide, and the second tuner
  needs a user band of its own.
- **MODCODs:** the MODCODs seen on a transponder during the last 30 days
  (for an ACM/VCM carrier, the list reported by the tuner with their shares)
  and the C/N required by the most demanding one, which the mux tree shows
  next to the provider.

- **LNB alignment:** measures how far off one reference carrier per band is
  received, and corrects the local oscillator frequencies of that LNB for all
  positions that use it (*LNB alignment* of a network in the mux tree).

The blindscan and the live view also work with cards whose tuners have no
selectable RF input (two tuners behind each connector, linked as master and
slave), such as the TBS 6508. The time allowed for a blind tune and for a
spectrum can be set per tuner.

Without the driver Tvheadend works as before. A build with its headers also
runs on other drivers.

Fixed dish and rotor
--------------------

An orbital position can be received through a fixed dish and through a dish
with a rotor. Both satellite configurations then use the same network.

- The fixed dish is preferred. Viewers and recordings use the rotor if the
  fixed dish does not receive a transponder and the rotor is free. Background
  work never moves the dish for this.
- The scan result, the C/N and the quality of the data are kept for each dish
  and shown in the mux tree. If the data through one dish keeps having errors,
  the running clients move to the other one (*Bad data of a way* in the
  general configuration).
- Scans and blindscans can use the fixed dish, the rotor or both.

Instant zapping
---------------

While a client streams, and for 30 s after the last one stopped, the muxes
marked for it, and optionally the most recently used ones, stay tuned, with a
ring buffer of their whole transport stream; a recording, a scan or an EPG
grab alone keeps none of them. A channel on such a mux starts from the
buffer, close to live, without waiting for the next tables, keys and
keyframe. An ECM prefetch over camd35 can keep the keys of chosen
services ready. Keeping a mux warm never moves a dish.

Settings: *Configuration → Stream → Instant Zapping*.

Remote control for TVF
----------------------

The page `/remote/` of Tvheadend turns a phone or a tablet into a remote
control for TVs that run [TVF](https://github.com/hctlnet/tvfrontend). It is a
web app: nothing has to be installed, and it can be added to the home screen.

- **TV:** power, volume and all keys. The colour buttons show what they do in
  an HbbTV application or in teletext.
- **Channels:** a list with logos, the current and the next programme, groups
  and a search. A tap changes the channel, and a long press opens the
  schedule, from which programmes can be recorded.
- **Recordings:** start and stop them, and play, resume or delete them on the
  TV.
- **Audio and subtitles** are chosen on the phone. Administrators can change
  the settings of TVF there as well.
- **Several TVs:** the page remembers the last one, and each phone has its own
  order. A TV can be limited to certain users.

A tablet shows the keys and the channel list side by side. The page is
available in English and German.

To set it up:

1. Add the TV in *Configuration → Remote control* of the new web interface,
   with its kind and its address.
2. Pair it there and confirm the question on the TV. To switch the TV on, its
   settings must allow this over the network. The MAC address is found by
   itself while the TV is on.
3. Open `/remote/` on the phone and sign in with an account of Tvheadend that
   may use the web interface.

LG and Samsung TVs are supported. On other TVs, only TVF itself is controlled.
The labels of the buttons, the choice of audio and subtitles and the settings
need TVF 1.2.0 or newer.

Regional variants
-----------------

Some broadcasters send a channel as several services that differ only for a
few regional programmes a day, such as ORF 2 for each Austrian state. These
services can be variants of a single channel. A client chooses one like a
sound track, and a recording can name the one it wants. *Map services →
Regional variants…* in the new web interface proposes the groups.

Other changes
-------------

- **Scan and services:** services come only from the tables of their own
  transponder. The SDT of another transponder makes none, and neither do the
  service lists of a NIT or BAT. A service that neither the PAT nor the SDT
  lists any more is deleted or disabled after a complete scan (network option
  *Services no longer listed*). A NIT entry that only repeats a known
  transponder is not scanned as a second one, and a NIT does not overwrite a
  tuning a lock confirmed.
- **Satellite setup:** Unicable groups (one or several masters send for the
  tuners that share a cable), a correction for the local oscillator of an
  LNB, an external command for a polarizer, and an external rotor command.
- **EPG:** EIT sections in a DSM-CC object carousel, as some operators send
  them (for example Sky Germany, up to 13 days). An EPG grab never moves a
  dish.
- **For HTSP clients:** internal channel tags on request, the DVB ids of a
  service, the CA system of its CA streams, HbbTV stream events (DSM-CC), the
  service ids of a channel in the channel list (a DAB traffic announcement
  names the station that carries it by one), and a scrambled channel without
  a key starts with "No access" instead of silence. [TVF](https://github.com/hctlnet/tvfrontend), a client for LG webOS
  TVs, uses them.
- **Codecs:** builds with FFmpeg 8 and 9; the FFmpeg it builds itself
  (`ffmpeg_static`, the default) is 9.1, which decodes DAB+ audio (AAC with
  960 samples a frame) with SBR and parametric stereo. DAB+ audio can be
  transcoded for clients that do not play it, also to FLAC: with "DAB+ audio"
  (Configuration → General → Base) set to AAC-LC and LATM, a transcode profile
  with the source codec "AAC with frames of 960 samples" makes FLAC of the
  second stream. A transcode profile passes the RDS stream of a radio service
  on as it is.
- **SAT>IP:** the server reads the input stream and PLS of a request (`isi`,
  `plsm`, `plsc`) and keeps the muxes a network has; the client asks for an
  input stream with `isi`.
- **Start:** large configurations load much faster.
- **IPTV:** HLS channels continue after failed requests and play encrypted
  segments. Server names are looked up in the background.
- **Fixes** across the code, among them in the descrambler and in capmt.

Building
--------

tvheadend-ng builds like Tvheadend, from the packages of the system alone.
What it needs besides is downloaded and built in the course of its own build,
as Tvheadend does with FFmpeg and its codecs, at fixed versions checked by
SHA-1 (`Makefile.decap`): [tvh-decap](https://github.com/hctlnet/tvh-decap)
with its plugins, [tvh-decap-air](https://github.com/hctlnet/tvh-decap-air),
[libdvbdab](https://github.com/hctlnet/libdvbdab) (and an FFmpeg of their
own with the AAC decoder and the AAC and MP2 encoders, for the plugins),
librtlsdr and libdvbcsa. None of them has to be installed first; one that
is installed is taken instead (configure says which).

### Packages

Debian 13 (trixie):

	$ sudo apt-get install autoconf automake bzip2 ca-certificates cmake g++ gcc \
	    gettext git libavahi-client-dev libdbus-1-dev libhdhomerun-dev libpcre2-dev \
	    libpugixml-dev libssl-dev libtool liburiparser-dev libusb-1.0-0-dev libva-dev \
	    make nodejs npm patch pkgconf python3 python-is-python3 wget xz-utils zlib1g-dev

Alpine 3.22: the packages of the builder stage of `support/Containerfile.ng`;
there `configure` gets `--python=python3`.

### Build

	$ ./configure
	$ make
	$ ./build.linux/tvheadend --decap_plugins build.linux/decap/build/plugins

Settings are stored in `$HOME/.hts/tvheadend`. `sudo make install` installs
the binary, its files and the plugins of the stages (to
`<libdir>/tvheadend/decap`); the installed Tvheadend finds them without
`--decap_plugins`. The log lists the stages that were loaded (subsystem
`decap`).

### The headers of the Neumo driver

The RF inputs, the BBFrames and the blindscan of cards with the
[Neumo driver](https://github.com/hctlnet/neumo-drivers) need its headers when
Tvheadend is built (`linuxdvb_neumo`). Installing the driver puts them into
`/usr/include/linux/dvb`. Without it, two files made from templates of the
driver tree serve:

	$ mkdir -p neumo-uapi/linux/dvb
	$ for h in frontend dmx; do
	    wget -qO- https://raw.githubusercontent.com/hctlnet/neumo-drivers/main/neumo/templates/common-$h.h |
	    sed -e 's/common_//g' -e 's/neumo_//g' -e 's/COMMON_//g' -e 's/NEUMO_//g' \
	    > neumo-uapi/linux/dvb/$h.h
	  done
	$ CFLAGS="-I$PWD/neumo-uapi" ./configure --enable-linuxdvb_neumo

A build with them runs on other drivers too; the features show up on frontends
of a Neumo driver only.

### Options of configure

These options are new:

| Option | Default | Needs | For |
| --- | --- | --- | --- |
| `decap` | auto | [tvh-decap](https://github.com/hctlnet/tvh-decap) 0.5.0 or later, installed or built (`decap_static`) | sub-muxes |
| `decap_static` | auto | cmake, c++, pugixml | tvh-decap, tvh-decap-air and libdvbdab built with tvheadend |
| `sdr` | auto | `decap` | software defined radios |
| `sdr_usb` | auto | librtlsdr, installed or built (`librtlsdr_static`) | sticks at this computer (without it, `rtl_tcp` servers only) |
| `librtlsdr_static` | auto | cmake, libusb-1.0 | librtlsdr built with tvheadend |
| `libdvbcsa_static` | auto | autoreconf | libdvbcsa built with tvheadend (descrambler, T2-MI stage) |
| `linuxdvb_neumo` | auto | the headers of the Neumo driver | RF inputs, BBFrames, blindscan |
| `dvbbuffer` | yes | - | instant zapping |

### Installed or built

The three `_static` options choose for tvh-decap (with tvh-decap-air and
libdvbdab), librtlsdr and libdvbcsa. `auto`, the default, takes an installed
one (pkg-config; for libdvbcsa its header and library) and builds the library
otherwise. `--enable-..._static` always builds it, at the fixed version;
`--disable-..._static` takes the installed one only. Without `decap_static`,
build and install these first, in this order:

1. libdvbdab, if the DAB stages are wanted;
2. tvh-decap, with `make DVBDAB=<prefix of libdvbdab>` for the DAB stages;
3. tvh-decap-air, for the receivers of software defined radios.

The plugin directory of an installed tvh-decap is taken at configure time;
`--decap_plugins <dir>` names another one when Tvheadend starts.

### Container image

`support/Containerfile.ng` builds tvheadend-ng on Alpine with all of it:

	$ docker build -f support/Containerfile.ng -t tvheadend-ng:<tag> .

Going back to upstream Tvheadend
--------------------------------

This line keeps what it finds inside a transponder - input streams, T2-MI,
MPE/GSE, IP and DAB contents - as sub-muxes among the muxes of a network,
and it moves the configuration to version 28 (upstream: 25). Upstream
Tvheadend does not know sub-muxes: it would load each one as one more mux
with the tuning of its transponder, and scan and grab EPG on each of them.

On the first start with the configuration of another version, Tvheadend
saves that configuration to `backup/<old version>.tar.bz2` in its
configuration directory (unless it is started with `--nobackup`). To go
back to upstream, stop Tvheadend and restore that backup; what was set
up since is lost then.

Support
-------

Questions and bugs about what this line adds belong here, not to the
Tvheadend forum or issue tracker. For everything else, see the
[Tvheadend documentation](https://docs.tvheadend.org).

License
-------

GPL-3.0-or-later, as Tvheadend. See [LICENSE.md](LICENSE.md).
