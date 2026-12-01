# open-shacccg runtime encoder subset

MIT-licensed encoder and GXP reader/writer subset of
open-shacccg commit 26da8ebc44717147d002c60d4a80cd6604aace7f.
The portable Vita native fragment backend uses these files to emit native
shader programs from validated draw-time IR; no game microcode or binaries
are in this directory. The full upstream compiler remains the offline
reference. M43 extends the writer locally to serialize dependent sampler
state relocation entries; the original upstream license remains intact. See LICENSE.
