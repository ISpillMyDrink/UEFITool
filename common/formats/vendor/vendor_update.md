# Vendor update containers

The update files that vendor flash tools write, besides the UEFI capsules. Each container is recognized by its
own size and signature checks, and the firmware image inside is parsed as usual.

## Messages

| Number | Level | Message |
|---|---|---|
| VUPD-001 | error | Insyde iFlash image size of ... bytes is invalid |
| VUPD-002 | error | AMI BIOS Guard PFAT header size of ... bytes is invalid |
| VUPD-003 | error | PFAT block ... is missing or invalid at offset ... |
| VUPD-004 | warning | PFAT block ... signature size is unknown, assuming 3072 bits |
| VUPD-005 | error | PFAT block ... signature runs past the end of the file |
| VUPD-006 | error | PFAT header names ... blocks, the file holds ... |
| VUPD-007 | error | AMI UCP module size of ... bytes is invalid |
| VUPD-008 | error | AMI UCP module checksum is invalid |
| VUPD-009 | error | Decompression of ... module failed |
| VUPD-010 | error | The ... module checksum is invalid |
| VUPD-011 | error | AMI UCP module at offset ... is invalid, the rest is kept as data |
| VUPD-012 | warning | Phoenix TDK item at offset ... overlaps the one before it |
| VUPD-013 | error | LZMA decompression of ... failed |
| VUPD-014 | error | Dell PFS payload checksum is invalid |
| VUPD-015 | error | Dell PFS entry at offset ... is invalid, the rest is kept as data |
| VUPD-016 | error | Dell PFS section at offset ... overlaps the one before it |
| VUPD-017 | error | Zlib decompression failed with error ... |
| VUPD-018 | error | Dell PKG section at offset ... overlaps the one before it |
| VUPD-019 | error | TAR parsing failed with error ... |
| VUPD-020 | error | TAR header at offset ... is invalid, the rest is kept as data |
| VUPD-021 | error | CAB extraction failed with error ... |
| VUPD-022 | error | Insyde SFX archive signature is invalid |
| VUPD-023 | error | 7-Zip extraction failed with error ... |
| VUPD-024 | error | Vendor update at offset ... could not be parsed |
