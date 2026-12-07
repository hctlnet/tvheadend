tvheadend-ng
============

tvheadend-ng is a line of [Tvheadend](https://github.com/tvheadend/tvheadend),
the TV streaming server and digital video recorder for Linux. It follows
upstream `master` and adds one thing above all: what a transponder carries
inside it becomes a **sub-mux** of that transponder, with services, scan, EPG
and channels of its own. That covers the input streams of a multistream
carrier, DAB ensembles, T2-MI streams and the IP streams of MPE and GSE.
Around this it adds radio from software defined radios, support for the
Neumo DVB driver, instant zapping, and a number of smaller changes.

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
| DAB ensembles as EDI, ETI-NA or TS NI | a sub-mux per ensemble, with its radio services, logos, radio text and slideshow |
| DVB-NIP (HLS over FLUTE) | a sub-mux per service, with its name, logo and EIT schedule |
| T2-MI | a sub-mux per PLP |
| a TS piped in a PID (data piping), also descrambled with a given BISS-1 key | a sub-mux |
| a format only its maker's software decodes, such as MicroMPX | a sub-mux made by an external command |

The stages that read BBFrames need a tuner that delivers them, which the
Neumo driver does (see below). Two network options let a scan look further:
*Find PMTs missing in PAT* and *Find TS in scrambled streams*. Logos that a
stream sends (DAB, DVB-NIP) become channel icons.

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

The tabs *Networks*, *Muxes* and *Services* keep their lists.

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
  serves the normal scan and narrow carriers.

Without the driver Tvheadend works as before. A build with its headers also
runs on other drivers.

Instant zapping
---------------

Muxes marked for it, and optionally the most recently used ones, stay tuned,
with a ring buffer of their whole transport stream. A channel on such a mux
starts from the buffer, close to live, without waiting for the next tables,
keys and keyframe. An ECM prefetch over camd35 can keep the keys of chosen
services ready. Keeping a mux warm never moves a dish.

Settings: *Configuration → Stream → Instant Zapping*.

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
  service, the CA system of its CA streams, HbbTV stream events (DSM-CC), and
  a scrambled channel without a key starts with "No access" instead of
  silence. [TVF](https://github.com/hctlnet/tvfrontend), a client for LG webOS
  TVs, uses them.
- **Codecs:** builds with FFmpeg 8 and 9; DAB+ audio (AAC with 960 samples a
  frame) can be transcoded for clients that do not play it, also to FLAC.
- **SAT>IP:** the server reads the input stream and PLS of a request (`isi`,
  `plsm`, `plsc`) and keeps the muxes a network has; the client asks for an
  input stream with `isi`.
- **Fixes** across the code, among them in the descrambler and in capmt.

Building
--------

tvheadend-ng builds like Tvheadend:

	$ ./configure
	$ make
	$ ./build.linux/tvheadend

Settings are stored in `$HOME/.hts/tvheadend`; `sudo make install` installs
the binary and its files.

These options of `configure` are new:

| Option | Default | Needs | For |
| --- | --- | --- | --- |
| `decap` | auto | [tvh-decap](https://github.com/hctlnet/tvh-decap) 0.5.0 or later, found by pkg-config | sub-muxes |
| `sdr` | auto | `decap` | software defined radios |
| `sdr_usb` | auto | librtlsdr | sticks at this computer (without it, `rtl_tcp` servers only) |
| `linuxdvb_neumo` | auto | the headers of the Neumo driver | RF inputs, BBFrames, blindscan |
| `dvbbuffer` | yes | - | instant zapping |

Build and install, in this order:

1. [libdvbdab](https://github.com/hctlnet/libdvbdab), if the DAB stages are
   wanted;
2. tvh-decap, with `make DVBDAB=<prefix of libdvbdab>` for the DAB stages;
3. [tvh-decap-air](https://github.com/hctlnet/tvh-decap-air), for the
   receivers of software defined radios;
4. tvheadend-ng.

The plugin directory of tvh-decap is taken at configure time;
`--decap_plugins <dir>` names another one when Tvheadend starts. The log lists
the stages that were loaded (subsystem `decap`).

### Container image

`support/Containerfile.ng` builds tvheadend-ng on Alpine together with
tvh-decap (and libdvbdab for its DAB stages) and tvh-decap-air, each from its
own build context:

	$ docker build -f support/Containerfile.ng \
	    --build-context tvhdecap=<dir> --build-context decapair=<dir> \
	    --build-context dvbdab=<dir> -t tvheadend-ng:<tag> .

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
