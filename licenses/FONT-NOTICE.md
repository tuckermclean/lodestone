# Page font attribution

The built-in glyphs come from the Protolith revision pinned in Cargo.toml.
The paths in the notices below refer to that repository. The accompanying
OFL.TXT covers the Terminus subset. The Liberation notice in font-license.txt
is retained for historical reference.

Package licensing

The Rust code and tools are available under either the MIT license
(LICENSE-MIT) or Apache License 2.0 (LICENSE-APACHE), at your option.
The optional Terminus subsets are under the SIL Open Font License 1.1
(third_party/terminus-font/OFL.TXT and NOTICE.md). The page-sans and
page-serif subsets in src/font/page/data are distributed under the
following Adobe/DEC notice.

Copyright 1984-1989, 1994 Adobe Systems Incorporated.
  Copyright 1988, 1994 Digital Equipment Corporation.

  Adobe is a trademark of Adobe Systems Incorporated which may be
  registered in certain jurisdictions.
  Permission to use these trademarks is hereby granted only in
  association with the images described in this file.

  Permission to use, copy, modify, distribute and sell this software
  and its documentation for any purpose and without fee is hereby
  granted, provided that the above copyright notices appear in all
  copies and that both those copyright notices and this permission
  notice appear in supporting documentation, and that the names of
  Adobe Systems and Digital Equipment Corporation not be used in
  advertising or publicity pertaining to distribution of the software
  without specific, written prior permission.  Adobe Systems and
  Digital Equipment Corporation make no representations about the
  suitability of this software for any purpose.  It is provided "as
  is" without express or implied warranty.

Per-strike notices from the PCFs:

Copyright (c) 1984, 1987 Adobe Systems Incorporated. All Rights Reserved.
Copyright (c) 1988, 1991 Digital Equipment Corporation. All Rights Reserved.
Helvetica is a trademark of Linotype-Hell AG and/or its subsidiaries.
Times is a trademark of Linotype-Hell AG and/or its subsidiaries.

# Terminus Font — attribution

protolith's `font-terminus-*` features embed a **191-glyph subset**
(printable ASCII `0x20–0x7E` and Latin-1 `0xA0–0xFF`) of **Terminus Font**,
by **Dimitar Toshkov Zhekov**, at 12 (regular only), 16, 20, 24 and 32
pixels, regular and bold. It is licensed under the **SIL Open Font
License, Version 1.1**: [`OFL.TXT`](OFL.TXT), copied verbatim from the
upstream release.

- Upstream: <https://terminus-font.sourceforge.net/>
- Version: 4.49.1, release tarball SHA-256
  `d961c1b781627bf417f9b340693d64fc219e0113ad3a3af1a3424c7aa373ef79`
- Extracted by `tools/gen-terminus.py` into `src/font/terminus/*.bin`
  (the tool documents the format and how to regenerate).

The subset, re-encoded into a different format, is a *Modified Version* in
the OFL's terms. protolith does not present it to end users as a typeface
named "Terminus Font" (the Reserved Font Name); the name appears only in
this attribution and in API documentation describing where the glyphs come
from. Programs that ship these glyphs must carry `OFL.TXT` with them
(OFL condition 2), for example alongside their own license notices.
