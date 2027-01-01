<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Provenance of the shared H.264 sources

All code in this directory is written for this project. Nothing is copied from another codebase.

The tables are facts of ITU-T Rec. H.264 / ISO-IEC 14496-10, the published standard. They were entered
from its tables for the encoder MFT (see `../mft-h264/PROVENANCE.md`) and moved here without a change when
the decoder started to use them. The decoder work reads the edition H.264 (06/2026), T-REC-H.264-202606-I.

`cabac_tables.cpp` is generated from the text of the same edition (Tables 9-12 to 9-33, 9-44 and 9-45) by a
script outside the repository. The 06/2026 text prints ctxIdx 541 of Table 9-26 as "641". The table rows are
consecutive, so the row is ctxIdx 541. Its values are equal to those of ctxIdx 497.
