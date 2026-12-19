# Device evidence index (stage 10)

This index lists every `kind = "device"` entry in
[porting.toml](../porting.toml). It is a read-only index: it does not change a
conclusion, a hash, a status, an eligibility or `release_ready()`.

Check it with:

```sh
python3 scripts/yudi-gpu/check-evidence-consistency.py
python3 scripts/yudi-gpu/check-evidence-consistency.py --porting porting.toml
```

The checker validates the `artifact_*` / `image_*` field format, the
`pending`/`UNKNOWN` semantics, device-reference uniqueness, and that the three
eligibilities and `release_ready()` are never assigned non-zero.

## Tiers

| Tier | Meaning | Count |
| --- | --- | --- |
| R | Read-only observation: register/log census or a fail-closed boot; no GPU/CM3/HFI write is claimed | 5 |
| W | A run that also involved an authorised device write (candidate flash or the recorded restore), while the evidence conclusion itself stays observational | 4 |
| E | Eligibility proof: a successful stage31/stage32 path. None exists | 0 |

Every entry below is `artifact_committed = false`: the `reference` is a
maintainer-local, gitignored `logs/` path, not a committed artifact and not a
clickable evidence link. The artifact SHA-256 values are copied verbatim from
`porting.toml`; they are not re-hashed in this repository.

## R — read-only observation

| Session | Date | rc | Decisive log line / result | artifact_sha256 | image_sha256 | image_pending |
| --- | --- | --- | --- | --- | --- | --- |
| `D1D23DE3-C93A-422C-8428-AF1C4C8A69AF` | 2026-12-08 | 0 | `all eight GPUCC registers read; stage=1 complete; probe rc=0` | `b063bdbf6d045e94da62645048da5fccb72272534107507e372dcb5940ec9c73` | `UNKNOWN` | true |
| `A74D8623-88B0-4605-8B7E-A551F2CB0F2C` | 2026-12-08 | 0 | `16 post-CX clock/RCG reads; CX vote/enable/collapse rc=0; no clock writes` | `2a8688ad5f9073943458eb02713ed8f6896ad620bba2f1e74be56fa96c538112` | `UNKNOWN` | true |
| `6D0B910D-BA66-4062-8184-560AE6FFC6A5` | 2026-12-18 | 0 | `yudi-stage40: census rc=0 read_only=1 stage31_eligible=0`; `commit_eligible=0 send_allowed=0 real_ddr_commit=0` | `edabfcc8e6ae81c814d56bb89a3a1a0db90f13753a535708246d2dd069b328b6` | `UNKNOWN` | true |
| `3C99CBED-3626-474B-BAC6-3EECA8E17578` | 2026-12-19 | -3 | `yudi-gmu31: platform core core=gmu-node-missing missing=0x0 ready=0x0 prepared=0`; `yudi-gmu31: stage31 rc=-3 retained=1 stage32=unwired` | `d21d19e6408b5918b85310bc3e973594ebbf201833ed7ca461ddf45947ae64ed` | `UNKNOWN` | true |
| `73EB5288-F241-4D7C-887D-A8E3E2A72E28` | 2026-12-20 | -3 | `yudi-gmu31: platform owner-not-ready core=ok missing=0x3f00 ready=0x0 prepared=0`; `stage31 rc=-3 retained=1 stage32=unwired` | `b6316d1665fed1272f3f4099ad4ff3e20332315bb8e2305a90be12afc5261ac6` | `05762e6a68cee0bb97b3346e621f32628981fcb11632fe34049634269d10cbd1` | true |

The last row's image hash is the `vendor_boot_b` value declared by the
package manifest, not a hash recomputed here; that is why `image_pending` stays
true. `6D0B910D` is the read-only census, `3C99CBED` is the fail-closed
`gmu-node-missing` session, and `73EB5288` is the fail-closed
`owner-not-ready` session. None of them proves GMU/HFI/ZAP/CP/fence/Metal.

## W — write-involved runs (observational conclusion)

| Session | Date | rc | Decisive log line / result | artifact_sha256 | image_sha256 | image_pending |
| --- | --- | --- | --- | --- | --- | --- |
| `C98C1744-1A5E-437F-84F3-B59898D9F263` | 2026-12-08 | 0 | `all 19 GPUCC registers read; probe rc=0; no panic or stream loss`; extended candidate restored after log collection | `59884d7edfa0730fcff10dff42c16cb629f2b090164bf981f15d6ca08ce2a245` | `UNKNOWN` | true |
| `2EA920E3-4CB8-4BFB-B316-E6ED14506A47` | 2026-12-08 | 0 | `stage2 candidate 7e80a929… booted after authorized vendor_boot_b flash`; `SMMU HLOS1 bit0/halt poll passed`; `AHB readback remained 0` | `da47fe449a7ed9a7c865f2fcfdc7562cbf2f697c5008a29cc21875d9259482b1` | `UNKNOWN` | true |
| `55EC11C7-A0A9-4A50-BFF3-7770CB35D913` | 2026-12-09 | 0 | `GPLL0 600 MHz locked/voted; 0x62000 bits15/16=0`; `GPUCC AHB=0`; B slot restored after collection | `1b0ce18cf1efa6a76348e72072059f57a18cc6c95e847f6cf835e214f8696342` | `UNKNOWN` | true |
| `C6DB899E-EB68-4813-97E1-851AC2F14F26` | 2026-12-09 | 0 | `seven HALT/ACK samples all 8/3`; `CX collapse/probe rc=0`; `no GBIF write`; hash-verified restore completed | `1434c77d10ed8d13f15a1018e7ff9d6ef100265a28f9256421c3416ea1781b49` | `UNKNOWN` | true |

The write in these rows is a candidate flash or its recorded restore. It is not
a GPU DDR commit, CM3 release, HFI INIT or stage31/32 success.

## E — eligibility proof

None. No device entry records a successful stage31/stage32 path, CM3 release or
HFI INIT. The three eligibilities and `release_ready()` remain 0.
