<tvh_include>inc/channels_contents</tvh_include>

---

## Overview

This tab is used to configure channel tags. Tags are used to define a 
set of channels - to group them, to aid searches, and similar. 
Tags are not required by Tvheadend itself, but are useful in media 
applications such as Kodi and are a requirement for using Tvheadend 
with Movian.

Tags marked *Internal* are not sent to clients. An HTSP client may ask 
for them as well (`internalTags` in `enableAsyncMetadata`, e.g. a client 
that reads settings from tags); it gets them only when its access entry 
has the right *Internal channel tags for HTSP* (or admin rights).

!['Channel tag'](static/img/doc/channel/channeltag_tab.png)

---

## Buttons

<tvh_include>inc/buttons</tvh_include>

---
