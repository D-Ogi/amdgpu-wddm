# Unit A BIOS SPI flash write test in system through the flash protocol of the firmware (2026-11-29)

One armed start of the EFI stage (`tools/efi/stage`, sources of f84b30556) on unit A, with the job `test` of its
flash module. The stage called `Open`, `Erase`, `Write`, `EraseWrite` and `Close` of the flash protocol of the
firmware on two free sectors of the outer volume: 0xD10000 and 0xD11000. This is step M2 of
[the flash page](../../../docs/design/p6-flash.md). The job erased both sectors at the end. It wrote no other
sector, no firmware variable and no boot configuration. The image after the test is not in this directory: it holds
the UEFI variable store and AMD and AMI firmware.

## The start

| Time (UTC) | Event | File |
| --- | --- | --- |
| 04:21:34 | The Windows start before it, after a cycle of the plug. The unit was off from 2026-11-26 | `bootinfo-before.txt` |
| 05:04:51 | The state before: route cks, `secure_boot_confirm=True`, HLKSvc, sshd and HlkCampaignGuard Running | `bootinfo-before.txt` |
| 05:05:06 | The stick held the menu pair of its newest kit and the stage copy in `\efi\wckft`, with no file of an earlier start | `session.log` |
| 05:06:27 | The start was armed: `bc250_tool=wckft` and `bc250_stage_set=tpmft`, for one start each | `session.log` |
| 05:06:38 | Clean shutdown of that Windows. Standby power at the plug: 12.6 W in two samples | `restart.txt` |
| 05:07:59 to 05:12:24 | Three cycles of the plug. The board did not start | `restart.txt` |
| about 05:15 | A person at the bench cycled the wall socket after the UART cable of the KVMpad was unplugged. The board started | `restart.txt` |
| 05:16:13 | A cycle of the plug by the operator of the lab cut the power of that board. See "The cut" | `restart.txt` |
| 05:17:08 | The stage wrote the result file, the log and the image file on the stick (time of the files) | `session.log` |
| 05:17:33 | Windows started on the persistent route of the stick | `bootinfo-after.txt` |
| 05:19:33 | The armed names were cleared from grubenv. The two names of the persistent route stay | `session.log` |

The stick started the stage copy `\efi\wckft\bc250-stage.efi` (2356200 bytes, SHA-256 `43571392...5740`) with
`unlock=0 tpm=0 acpi=0 iommu=0 sb=0 flash=test flash.sector=0xD10000 flash.reset=1 log=line`. The flash module was
the only module that was on. The signature of the stage copy is the signature of the image key of the project.

## Result

1. The firmware had the flash protocol `755B6596-6896-4BA3-B3DD-1C629FD1EA88` when the stage ran
   (`bc250-stage.log`: `flash: job test, flash protocol at 0x7E213C58`).
2. Both sectors were free (`bc250-flash.result`: `sector-place free`, `next-sector-place free`).
3. Each of the 22 steps answered status 0x0 and was as expected. A read in the session after each write showed
   the bytes that the write left (`bc250-flash.result`: 22 lines `test ... as-expected`).
4. The erase of the first sector left the pattern of the next sector (step 13). The write of 4 bytes at 0x28 of the
   first sector left those 4 bytes and no other byte (steps 14 and 15).
5. The two sectors read FF at the end, in the session (steps 17 and 19) and outside it (steps 21 and 22).
6. The three digests of the image are the same before and after the test. `sha256` and `sha256-after` are
   `ee9e3c4ebc7370310d11261c9821687c29d3f6b790cb83c9fd13978ee73d6d7e`. `base` and `base-after` are
   `0817b85481ef1aa3e8d1971e1d6a33152bf637867f8619e5a01ae5c5a276a28e`. `store` and `store-after` are
   `cc34f61f45752b3082b9dfe5fa82f8df8606437564c10affdf9b925a212f5bd9`. `diff-in-sectors`, `diff-in-store` and
   `diff-elsewhere` are 0.
7. The name of the base is the name of the programmer read of 2026-11-19 (image SHA-256 `73da918f...e596cc`).
   The image after the test differs from that read in 0 bytes outside the variable store and in 43830 bytes
   inside it (`identity.txt`).
8. On the host, the 8192 bytes at 0xD10000 of the image after the test all read FF (`sectors.txt`).
9. The SHA-256 of the image file is one value on the unit, in the result file and on the host (`session.log`).

The result file ends with `dump yes` and `status ok`.

## The time of each call

S is the sector 0xD10000 and N is the sector 0xD11000, 4096 bytes each. The time stamp counter of the processor
gave the time (3194858 ticks per millisecond).

| Step | Call | ms | Step | Call | ms |
| --- | --- | --- | --- | --- | --- |
| 1 | `Open` | 0 | 12 | `Read` S | 3 |
| 2 | `Read` S | 3 | 13 | `Read` N | 3 |
| 3 | `Erase` S, erased already | 3 | 14 | `Write` 4 bytes of S | 0 |
| 4 | `Read` S | 3 | 15 | `Read` S | 3 |
| 5 | `Write` S | 43 | 16 | `Erase` S | 26 |
| 6 | `Read` S | 3 | 17 | `Read` S | 3 |
| 7 | `EraseWrite` S | 68 | 18 | `Erase` N | 23 |
| 8 | `Read` S | 3 | 19 | `Read` N | 3 |
| 9 | `Write` N | 43 | 20 | `Close` | 0 |
| 10 | `Read` N | 3 | 21 | `Read` S, outside the session | 1 |
| 11 | `Erase` S | 24 | 22 | `Read` N, outside the session | 1 |

## The cut

The plan allowed one armed start. Three cycles of the plug did not start the board, and the armed start waited.
A person at the bench then unplugged the UART cable of the KVMpad and cycled the wall socket, and the board
started. Two seconds after a reading of 95.9 W, a cycle of the plug by the operator of the lab cut the power of
that board. The command of the cycle read the power and did not stop on the reading.

The board was in its first POST. No start of Windows is between 04:21:34Z and 05:17:33Z. The files of the stage
have the time 05:17:08Z, after the last cycle of the plug. So the armed job had not run when the power was cut,
and no write to the flash was cut. The last cycle of the plug then made the one armed start of this record.

A cycle of the plug goes through one command that reads the power two times. The command refuses when a reading
is 20 W or more.

## The monitor output

An HDMI capture adapter on the monitor output of the unit recorded the start, at 2 frames a second from
05:15:59.866Z. The frames are not in the repository. From frame 63 (about 05:16:30Z) they show the menu of GRUB.
From frame 91 (about 05:16:44Z) they show the console of the stage in a text mode of the firmware: the 42 lines
of `bc250-stage.log`.

## Limits

- n = 1 unit, one start, one image (the image of the SPI write of 2026-11-19).
- The test wrote two free sectors. The first sector of a volume was not written, so the bookkeeping of `_FVH` is
  not measured.
- The erase of 3 ms (step 3) was the erase of a sector that was erased already. Whether the protocol skips the
  erase of such a sector, or the chip ends it at once, is not known.
- Secure Boot was read in Windows before and after the start, not in the start itself.
- The time of the two reads of the whole image (16 MiB each) is not known: the log has no time.
- Why the three cycles of the plug did not start the board is not known. One start after the UART cable of the
  KVMpad was unplugged does not prove that the cable was the cause.
