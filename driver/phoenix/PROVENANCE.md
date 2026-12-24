<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Phoenix library provenance

Upstream source: `torvalds/linux` tag `v7.3` commit `c03c1a14507dfaf8b856c2608f9ac216021fc222`.

Licence gate: only `MIT` or `GPL-2.0 OR MIT` files are permitted. Zero files come from `include/linux/`.
The files listed below are staged at build time by `tools/stage_linux_v73.py` with SHA-256 verification.

## Local patches

| Patch | Target | Reason |
|---|---|---|
| `patches/0001-gfx-v11-0-per-adapter-rlc-autoload-info.patch` | `drivers/gpu/drm/amd/amdgpu/gfx_v11_0.c` | Move mutable file-scope `rlc_autoload_info[]` into per-adapter storage (ADR 0022) |
| `patches/0002-gmc-v11-0-bound-spinlock-tlb-poll.patch` | `drivers/gpu/drm/amd/amdgpu/gmc_v11_0.c` | Bound spinlock-held TLB poll loops to at most 50 microseconds total without racing `adev->usec_timeout`. Skip invalidation and semaphore release on semaphore timeout, and propagate timeout errors (ADR 0022). |

## Upstream MIT files (237 files)

| Path | Kind | Licence | Bytes | SHA-256 |
|---|---|---|---:|---|
| `drivers/gpu/drm/amd/amdgpu/ObjectID.h` | header | `MIT` | 48025 | `8f5a5dc001686ddae347332547f8767b83f33981a953877b95fabd8ca1313d4a` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu.h` | header | `MIT` | 42872 | `40ab2e3907dcb8d121505dcdd76c1bf10b1775b7504f2a115c2fada5577cb12b` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_acp.h` | header | `MIT` | 1567 | `c08ec39c9617aa8307183df8e6ff2de79e00bda83f2157586aa7d94c2d5ddc59` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_acpi.h` | header | `GPL-2.0 OR MIT` | 5662 | `b30ef764b66eebae8b402998eb4970131df81e7cc59a65d4cde230cd5a70818a` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_amdkfd.h` | header | `MIT` | 18790 | `bc1a29159c9de0589dc89aa6eb60bf7f71d3c8d1aa7e4d7859a9facaed1df0fd` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_atombios.h` | header | `MIT` | 6339 | `0247ad297df56603ece4e6a15a4687beb8ba694bdb0e6a04128b6f5109676163` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_atomfirmware.h` | header | `MIT` | 2835 | `012890d4a9f93f7e5c3c368853484146c8b4a1dbc4a9ea25162ebd807f724e1f` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_bo_list.h` | header | `MIT` | 2493 | `a09afed162941d770185b90bfa09c4640e9c7fd8e2ee9df47028480cebde001e` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_cper.h` | header | `MIT` | 3584 | `a8c7c3cebe7ffba81e512b7ebb8c104b09ff735bf1a559af74100e9a70f12d0d` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_cs.h` | header | `MIT` | 2536 | `6b898ff128ead0452e58df03d6496fbd6486155f0d6340e1cb5a45583c36ac0e` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_csa.h` | header | `MIT` | 1891 | `13505a89f18efa5fe3a8900073de116ced21f3e74874cac5d009fb953ef4330c` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_ctx.h` | header | `MIT` | 3445 | `26052d70d75569479e657ceb97f6c93533a4da2f65bb1d84b2f98a30a1a8dd15` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_debugfs.h` | header | `MIT` | 1838 | `bb336696f19bdb79b260645bccbc867c9478435916cda5d4f347846130569952` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_df.h` | header | `MIT` | 2584 | `e757b884f0c2ff0f1858b856cb25e83f57e398877239e6a3303feefb2f147914` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_discovery.h` | header | `MIT` | 2346 | `1aaedf50b26143e477a717d0656d2fd5d4f0c13a2c418988a789237f24024eab` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_doorbell.h` | header | `MIT` | 15468 | `43baa3fc530e3a22f458b2202c1b16db974de53b6d35e45d88514791ee4680a6` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_eviction_fence.h` | header | `MIT` | 2545 | `89b0682aef18157414415efcd46bb9cc0bbb56dfeef6e944a47da2992d053aa7` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_fdinfo.h` | header | `MIT` | 1641 | `5e3fecf96241ef5f2dec05c8c944f63a5b47f90fe650b530eab9723709139259` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_gart.h` | header | `MIT` | 2886 | `a85ed422b1cc0eabde14ef930a41e7c4970fc520e7a0f9f0ee2e7f5990442919` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_gds.h` | header | `MIT` | 1480 | `abd914eb6f122495646b241c2d8341c66d9414644ff80274f22b49771c9260ac` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_gem.h` | header | `MIT` | 3442 | `51fefa183fcd0624e8ad997c493e6973133c1ec396c3250f98d722e1f8f6998f` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_gfx.h` | header | `MIT` | 23909 | `5b02b1742fda2e7b552730f6d62bc0f339e8ea0174d33815cf33cedd3ee95112` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_gfxhub.h` | header | `MIT` | 1985 | `15eb5958598e864d0cf4c340ec5df01c0213362d0b3c9d1ce1528acca4eaaf35` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_gmc.h` | header | `MIT` | 16807 | `8650a3df11e984705f9092e61bad01b71ce4c26666c82a80bb57fff71d2a24a0` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_hdp.h` | header | `MIT` | 2152 | `3f2433a4452ec5d1d619568957b537db0eb3694d94d18040a1d789acc831ae1d` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_hmm.h` | header | `MIT` | 2596 | `d56d526ede3da7120cee478f8fa890e07e4ad4960b651421ebc001856d28580b` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_ids.h` | header | `MIT` | 3254 | `6654f0363cf2fc8b044545482d57ec6b6eed6946e55c80957a51ab4b5b72feb1` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_ih.h` | header | `MIT` | 4514 | `a40a0310c00c69adaf0c845c2917294c02cea65aafc7f3e51f66680593d5a3fc` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_imu.h` | header | `MIT` | 2091 | `cd1f068d2fe6d6065ef7baee465f2e1e92a37a7c0e8bfca13f25f7813bc00753` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_ip.h` | header | `MIT` | 4568 | `dde3a58612933f890921698b3dd05ec8cb4595f4ceeb366baf94ec3f178d7e97` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_irq.h` | header | `MIT` | 4775 | `72aa3eadfe439463982331d5ccf011339d80c91a2556212474e12dfdb04fdc0b` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_job.h` | header | `MIT` | 5481 | `300e9354febeaecdf298fd2bd1f9b389dfae060c71a3e9c79046d50d6ccf7428` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_jpeg.h` | header | `MIT` | 6623 | `724dc9745e4c4e5cf68178b7890dd64215d0fd2fb59c1b4ac19b3eb3fdaed8ee` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_lockdep.h` | header | `MIT` | 913 | `99df6099626efd27fcdc9ed826b57ad8c90ceb6f43bd96caabaeb5654177d85f` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_lsdma.h` | header | `MIT` | 1926 | `068872d60f38ea8a621170accd9f6df3cde63c66e2bfa365367942fe11d7e8ee` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_mca.h` | header | `MIT` | 2281 | `a39e7e03cbbad79141ae6811166af0706245fd78861bc588ede9ca39847e29ef` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_mes.h` | header | `MIT` | 21018 | `04d60c118c1123a28570e2c7c85fb661d44abf0eb83e4d3295446cc9baa68fd2` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_mes_ctx.h` | header | `MIT` | 3486 | `da82174d8e58210e60fda91efe3a74ec91274c87e73fd42be22b5a5151dc2410` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_mmhub.h` | header | `MIT` | 2789 | `8851be4d73d9a8524e5e739c96c8cb44245b2311f1c1257437ba9c80c1d14f93` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_mode.h` | header | `MIT` | 20726 | `12416cc99c30c98c88c3ea1892450e4384d3c6da33a4e416453a7142c9ab2a4a` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_nbio.h` | header | `MIT` | 5257 | `fb226001554c88fc35fb37a0b155c778c8e4763a2073e2e11b5368698fd2b9ac` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_object.h` | header | `MIT` | 9814 | `94b86d4dc95132a5dd6048adc7826ef781229d656f4f1e42d8ed167f8d68aef8` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_psp.h` | header | `MIT` | 22736 | `41b26a6310a042d1ed219006e88da5320d0994b8a1298370fc1a808b29e043a5` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_ras.h` | header | `MIT` | 31001 | `7aa3c24162247436d2ca55f3cdb081af11a29cddc8cdb5fe0f4ffe7b80fc11d2` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_ras_eeprom.h` | header | `MIT` | 4832 | `a393602024f446f1a48bcdaadebdfa6b9312da8ab2c9b0ceb4b69922d593218c` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_reg_access.h` | header | `MIT` | 7321 | `e47ffc00971107c3ed9aaf06e589dcabb826daaacc14596431e8b5f744476504` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_res_cursor.h` | header | `GPL-2.0 OR MIT` | 4897 | `ddeedf3a378ea14a470888b3b1ae55f8222d4b8a829084c197117603c57689fa` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_reset.h` | header | `MIT` | 7411 | `5959341d0fa60f1e37e9b61c510029251bf101f336c0e03c84d016ea6ce8bd7e` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_ring.h` | header | `MIT` | 21085 | `d791cc949412dff2ecc906bca12467a42c2d98681a2089fdb569a45b7f27832e` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_ring_mux.h` | header | `MIT` | 5193 | `e544f451d5e8c198f1d6becc1f1e00497598abd121ca847a64b53feae457e063` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_rlc.h` | header | `MIT` | 15098 | `144e04a6382c18c1690babbf3fb5983fb785c8e65a10701b05dedaa64f64acef` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_sa.h` | header | `MIT` | 2784 | `a3efd1f90695711c66dbad5e6e19a5b6831d9d3d34e5a3cd79011b629c9f3575` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_sdma.h` | header | `MIT` | 6209 | `8026a529ad2d720b4c39a7d5c3f6b335353cf48cc53056ada8a76e97f25cecca` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_seq64.h` | header | `MIT` | 1944 | `ea5bcbd1b375c6c40dcd82a6651a8d12cb3dde923a38ad65a2fc7543c866091f` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_smuio.h` | header | `MIT` | 2239 | `5b189f060c80f44dd1c5dfe4c3dccb25c8ad47484877a15561dfed6a090ac75f` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_socbb.h` | header | `MIT` | 3264 | `13b4070f2b0b2ece3d2bd132d67bc107cd64c765c5980d38266d87eb5f22185f` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_sync.h` | header | `MIT` | 2523 | `0854e802504a6637d252b063ca11b139f10676320f3fb5efc70481374931098f` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_trace.h` | header | `MIT` | 23208 | `ba01a653913e81180211d82b81fb4e51a3080bd78c3b0dac00f20ee225df2c41` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_ttm.h` | header | `MIT` | 9928 | `55f7a49bf2cb13a567995747c8a9ffdf6d8b43c8bf3c57547d286edabd87f6b4` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_ucode.h` | header | `MIT` | 21072 | `222b508dfd40897ead5aecd207ab54c015c311c50e96246a962c1eb29c63b1e0` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_umc.h` | header | `MIT` | 6018 | `315fbb5cabcaf731e014559a1d0af12df79dc1c7ed6d48b8d33b379cd7fb0543` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_umsch_mm.h` | header | `MIT` | 7566 | `cb4e82f1f30be4e8536f78375942b498647a651de6cce75d48facc032567a19b` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_userq.h` | header | `MIT` | 6540 | `7cab0c02470812212d38a81d76afc46642427c220ac7bd3c0bf4465c2e086ade` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_userq_fence.h` | header | `MIT` | 2750 | `9c1a05c12675312297bf4168ab8c4f430a9a271f9d0b90527afda41caa882061` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_utils.h` | header | `MIT` | 3972 | `12566838cb61f79a7ac6d007be20c1fda1ab810c794a40a0dc603b084724fc23` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_uvd.h` | header | `MIT` | 3674 | `8a863d7b7f51cf7dbca45e83a04bab36927f4a6cbb376fa60129be11ec4a3f78` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_vce.h` | header | `MIT` | 3403 | `f9cc9a24ef587966decd20441300b578931a2fac3a3d7422187e8e01308734c9` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_vcn.h` | header | `MIT` | 19258 | `aae122032df161880e34d2e17cfd546e128e2572bcc8fc505fb434b3a14a3ac3` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_video_codecs.h` | header | `GPL-2.0 OR MIT` | 1719 | `afa67007f660ea6f75d419457d97c393628e4134c17738fd926f98e7590a2070` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_virt.h` | header | `MIT` | 19234 | `2b03c5507528aa4fbb48643290ff401152a7245c909d77c9f165dd9509871e25` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_vm.h` | header | `MIT` | 23141 | `8cdb47443ed20307fb5bfcc9345371d6e89343cd39c411bda20ac7377b46eb6d` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_vpe.h` | header | `MIT` | 4087 | `7b4975f64c08e192f8a43a84bb20a6306640628993b5a6b7b2e4c80a15aa163a` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_vram_mgr.h` | header | `MIT` | 2894 | `9bae0fd9d6a728b68c420a83444419cc6c6e3b73e19c1aad66315c817df7abac` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_wb.h` | header | `GPL-2.0 OR MIT` | 3054 | `ba403dd6faf725d75c84d8be0891376c1364898719ce30b22d647bf581b1ac0d` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_xcp.h` | header | `MIT` | 6939 | `e26b4de28493dfe30af65fe167c3bd3e2dc7d21e948fff40d93509f527e96fc8` |
| `drivers/gpu/drm/amd/amdgpu/amdgpu_xgmi.h` | header | `MIT` | 4611 | `28dba14846cb0470ce12a90545c24e557b7c7e38a8e071677134d93005d418e3` |
| `drivers/gpu/drm/amd/amdgpu/amdgv_sriovmsg.h` | header | `MIT` | 17886 | `48822266a9f43c40ba93d51613feab19a72f8f377e93a337b84841992a63646e` |
| `drivers/gpu/drm/amd/amdgpu/athub_v3_0.c` | block-source | `MIT` | 4063 | `851550c0c9e48ebce0729c2e7ea7bc1f8a6e09fead470fd1dc67ca4f393418c5` |
| `drivers/gpu/drm/amd/amdgpu/athub_v3_0.h` | header | `MIT` | 1373 | `e7926b322c8485f41d0fcb8118235e964d80a0dbb3156fa674ffdd5e1dfeb6e9` |
| `drivers/gpu/drm/amd/amdgpu/atom.h` | header | `MIT` | 5170 | `f67723a000d98959c73c14a269afd22033a7425ec712129a14c4ab27fb5103fa` |
| `drivers/gpu/drm/amd/amdgpu/clearstate_defs.h` | header | `MIT` | 1513 | `70eb9f9a57d2cacb2ee2d7b9f17485384019ac03c845ce4bea941acdae137285` |
| `drivers/gpu/drm/amd/amdgpu/clearstate_gfx11.h` | header | `MIT` | 28922 | `8eee769a26ed99373c54255c436c6f3003124e09d604752f080a4b1777a531af` |
| `drivers/gpu/drm/amd/amdgpu/gfx_v11_0.c` | block-source | `MIT` | 235295 | `2bd46049b5cd45931da1e92b6cce29ad36eebb741f850812413e218bb6aacb12` |
| `drivers/gpu/drm/amd/amdgpu/gfx_v11_0.h` | header | `MIT` | 1346 | `002a99495bd91ce2c25ad9168285d94056fd1d76b6b7308ac600bbb40c51f99d` |
| `drivers/gpu/drm/amd/amdgpu/gfx_v11_0_3.h` | header | `MIT` | 1245 | `06c441cd8754ea0cbe7619e49c71883a97e9bafaef525b50fe27e0e7de42d6dd` |
| `drivers/gpu/drm/amd/amdgpu/gfx_v11_0_cleaner_shader.h` | header | `MIT` | 2019 | `800bd7f284eb7413a576d5c640f92287fde48ec2d11d673b5cdf5d1cf8754cc1` |
| `drivers/gpu/drm/amd/amdgpu/gfxhub_v11_5_0.h` | header | `MIT` | 1267 | `6c7c544d3623931ca637385a1b721e78c5c7b84bf8d8d894f1d790aa140b187c` |
| `drivers/gpu/drm/amd/amdgpu/gfxhub_v3_0.c` | block-source | `MIT` | 18497 | `6764dc87d92e9c9b749a59e964d69193cd44e60cac1bcda155965b757fe1fae9` |
| `drivers/gpu/drm/amd/amdgpu/gfxhub_v3_0.h` | header | `MIT` | 1258 | `bc41023a9e3d58638d3b6ebb1a8b1b5b063d2ffc8a39fe0f3953c7ffeb117833` |
| `drivers/gpu/drm/amd/amdgpu/gfxhub_v3_0_3.h` | header | `MIT` | 1264 | `687ccefb5af886c720cdf7d679dae76e0662415502f742141737e2a53ff6e1b0` |
| `drivers/gpu/drm/amd/amdgpu/gmc_v11_0.c` | block-source | `MIT` | 28674 | `b3abd3bd7843dd886fb8bf1ec5f816af6ffb0d22237a3cd4d298cc365ffaa9bb` |
| `drivers/gpu/drm/amd/amdgpu/gmc_v11_0.h` | header | `MIT` | 1312 | `29352f41b78dcd2ecf9edc1f3ab471827bef00b37ad18c1445d576edeebf76f8` |
| `drivers/gpu/drm/amd/amdgpu/hdp_v5_2.c` | block-source | `MIT` | 7915 | `28a985c078156ad56ae6565794fa2e0cbc491f60392402cdcd691cb89319b1c5` |
| `drivers/gpu/drm/amd/amdgpu/hdp_v5_2.h` | header | `MIT` | 1273 | `61ba3ad96f0b40172fc9adc06f6d353454fe113b6c2b95dd149c52c7a22782fc` |
| `drivers/gpu/drm/amd/amdgpu/ih_v6_0.c` | block-source | `MIT` | 23913 | `816d5cf4e5791d27f7b432311113ccef40c2b1dd1b3d3fdfd4c99d489bffe239` |
| `drivers/gpu/drm/amd/amdgpu/ih_v6_0.h` | header | `MIT` | 1258 | `e5fd5ed8286c5dd1b22388591e05dd8c87e75fc7a4f33418ab168510e790b3a2` |
| `drivers/gpu/drm/amd/amdgpu/imu_v11_0.c` | block-source | `MIT` | 20383 | `4347f0dd1d8ec54c8461ce1315be8253b1a1dbb5eefe0e43a3eff101cdc64982` |
| `drivers/gpu/drm/amd/amdgpu/imu_v11_0.h` | header | `MIT` | 1254 | `32d6650aa8226a453258cb0394824cf7623b55de67b5f4253009b0d1c58d8b99` |
| `drivers/gpu/drm/amd/amdgpu/imu_v11_0_3.h` | header | `MIT` | 1261 | `a22282a08ae115fcadbc7de2f2afc8aa20e06162a2d4032372042152b23be812` |
| `drivers/gpu/drm/amd/amdgpu/lsdma_v6_0.c` | block-source | `MIT` | 4569 | `94ba4b48b3c550d174430ed4598ee47e02e49494673acdce64ed90fdb11d0364` |
| `drivers/gpu/drm/amd/amdgpu/lsdma_v6_0.h` | header | `MIT` | 1304 | `8bfd5d2deed523a103bae91e9e4e68b4b4862c2de46171a5005b7a109b18f06a` |
| `drivers/gpu/drm/amd/amdgpu/mes_userqueue.h` | header | `MIT` | 1556 | `1ce0ff1bf68cd2fe9c93e5be6b6a45c5b0558b088391c348a44827c62cf2f3dd` |
| `drivers/gpu/drm/amd/amdgpu/mes_v11_0.c` | block-source | `MIT` | 64726 | `1d7cab9c887f1cbaaba452366d7a63412b5d42fa4d8b35e1bd68a6be97febca0` |
| `drivers/gpu/drm/amd/amdgpu/mes_v11_0.h` | header | `MIT` | 1259 | `621ca0adc45c0d251d38c3cba6b2a42479735bb6af901b45723c1f4c056620d5` |
| `drivers/gpu/drm/amd/amdgpu/mmhub_v3_0.h` | header | `MIT` | 1253 | `30c3b2d96f4dc744904a14b274980066de782a4337056e249ea5f5e64ffc0c5f` |
| `drivers/gpu/drm/amd/amdgpu/mmhub_v3_0_1.c` | block-source | `MIT` | 20773 | `735f191f721e65661049665532c5a7980959d2bb9e24e7ff081507151625b349` |
| `drivers/gpu/drm/amd/amdgpu/mmhub_v3_0_1.h` | header | `MIT` | 1259 | `87fd8052b24be88916f1dd7e4a7a03460526cc83c88caa694f5bf3fc1fb77993` |
| `drivers/gpu/drm/amd/amdgpu/mmhub_v3_0_2.h` | header | `MIT` | 1259 | `6b62282693785ff2b2b629686f4a13e013e3e715662c24cc5bfcf08f562a332f` |
| `drivers/gpu/drm/amd/amdgpu/mmhub_v3_3.h` | header | `MIT` | 1254 | `6cb6b4e4d25291aa622b9d7305bb666029597f52800c67b967b0ff92a1c84beb` |
| `drivers/gpu/drm/amd/amdgpu/mxgpu_nv.h` | header | `MIT` | 3188 | `f9983b12acd8816ae353074c4d02c849ff4d80dfbdfcd5d5107d4abfb6e65a4c` |
| `drivers/gpu/drm/amd/amdgpu/nbio_v4_3.h` | header | `MIT` | 1447 | `57c1648c1c9c2855532f13c264d9effdb2273053f8bdc659952b40760f7698c3` |
| `drivers/gpu/drm/amd/amdgpu/nbio_v6_1.h` | header | `MIT` | 1341 | `aa4038ee733f52bf5416b8b1e7fae24f14a00678f5ae7c1e51ba84efc6a284a3` |
| `drivers/gpu/drm/amd/amdgpu/nbio_v7_0.h` | header | `MIT` | 1341 | `a7b657001984988b0e43408cc5a32472449a0c76973ea7d2caad2088fcda84d6` |
| `drivers/gpu/drm/amd/amdgpu/nbio_v7_4.h` | header | `MIT` | 1386 | `3f33742318ee5bf3a806e97e2b8a1738336feaa39e9d4006fd0afd6626218503` |
| `drivers/gpu/drm/amd/amdgpu/nbio_v7_7.c` | block-source | `MIT` | 12723 | `92ab95510899750e407a4cc35e2a06c1a37da2ffa458e4f40dfd72e48d3b2f5a` |
| `drivers/gpu/drm/amd/amdgpu/nbio_v7_7.h` | header | `MIT` | 1404 | `f5a1fb86538b4a57c462ca569ce9c3d241522ad57820ba7769f8092ab5460c3e` |
| `drivers/gpu/drm/amd/amdgpu/nvd.h` | header | `MIT` | 29789 | `0a4de0b61f8be33d83e7dc1af4b96370898af36d211f296daf018e72820ea0eb` |
| `drivers/gpu/drm/amd/amdgpu/psp_gfx_if.h` | header | `MIT` | 26757 | `e12b7894cc9cb30a7de5e6707d7af60908941e85fcdcd562dc27b58a9d80f6ee` |
| `drivers/gpu/drm/amd/amdgpu/psp_v13_0_4.c` | block-source | `MIT` | 10809 | `986f7475c59ac988e9b7a10f32dda0ef5f114e321e4a70f9ad7cfbc9ec294a54` |
| `drivers/gpu/drm/amd/amdgpu/psp_v13_0_4.h` | header | `MIT` | 1280 | `e1484004c46e991f664d44750a1d3723ef5571c58d90797c79e14e1eaf65a93f` |
| `drivers/gpu/drm/amd/amdgpu/sdma_common.h` | header | `MIT` | 1740 | `1e9d9423508df288bb3804fb42bc060605445dd14d31a5ea9ac5df7e6ce7c80b` |
| `drivers/gpu/drm/amd/amdgpu/sdma_v6_0.c` | block-source | `MIT` | 59538 | `3b60e33ef665cc12c640d4c921e2ce95ce9f14cdc97f61cd25dcafffcc002686` |
| `drivers/gpu/drm/amd/amdgpu/sdma_v6_0.h` | header | `MIT` | 1334 | `c0fd180b00298a639dfa6328d322e1e526750b905d5bd80d81ba51f4427a10fc` |
| `drivers/gpu/drm/amd/amdgpu/sdma_v6_0_0_pkt_open.h` | header | `MIT` | 331202 | `d01f73f53b8bf9f287880f07b6287b4d9522494b0fa57fb33ea92c93a8623dbe` |
| `drivers/gpu/drm/amd/amdgpu/smuio_v13_0_6.c` | block-source | `MIT` | 1699 | `fe2d09ab1830793e72bb433b25b640c334e5ffd84e9d5aa146dce1d3f57c046a` |
| `drivers/gpu/drm/amd/amdgpu/smuio_v13_0_6.h` | header | `MIT` | 1315 | `d2a23553e48921568b72ea9b60111b0b948d0ec7b256a99929dc57aa0fba342b` |
| `drivers/gpu/drm/amd/amdgpu/soc15.h` | header | `MIT` | 4018 | `60919148939508a57f830313c6ee11d51cec873b88cacf6e7263f2cd56e35bfa` |
| `drivers/gpu/drm/amd/amdgpu/soc15_common.h` | header | `MIT` | 9201 | `3bd3e7f95e5ff9637e4608be639355a3fa82b9dad6635623104f6e084e9bfda6` |
| `drivers/gpu/drm/amd/amdgpu/soc15d.h` | header | `MIT` | 25520 | `f39adef602b90ac33036d15a7710e51242ec822f826e8a9823ab466a493325f1` |
| `drivers/gpu/drm/amd/amdgpu/soc21.c` | block-source | `MIT` | 35991 | `261ef53a3a67031f98b4b0b4fa2922674be88d3afa1a02031e6f0828ac057410` |
| `drivers/gpu/drm/amd/amdgpu/soc21.h` | header | `MIT` | 1350 | `72f1f17a168b40a86ba3090a479519f2cb0be8e7d606b788c67323c7d817a583` |
| `drivers/gpu/drm/amd/amdgpu/ta_rap_if.h` | header | `MIT` | 2861 | `5e2d8b480a08fa65dffc680277a2592fe5dd2646ea3dfdd7e2aecb8c47002a33` |
| `drivers/gpu/drm/amd/amdgpu/ta_ras_if.h` | header | `MIT` | 6812 | `91d6fab8e440754cdf80890a41a4e2f706a464e5acc6a91b3c9b1065ab1b9ffc` |
| `drivers/gpu/drm/amd/amdgpu/ta_secureDisplay_if.h` | header | `MIT` | 7261 | `029294e161e358f11c5343120a3673d37b96e49b0c614150a1dae9969a1dc7c2` |
| `drivers/gpu/drm/amd/amdgpu/ta_xgmi_if.h` | header | `MIT` | 6004 | `9c708973e20f86f7a2dd73d79d473b7af757f0173995a2e9e5794733107df583` |
| `drivers/gpu/drm/amd/amdgpu/umc_v8_10.h` | header | `MIT` | 2893 | `7f3972173f3f6a43231707140c8deb35f95ccfb56e2944f17dce8bbe2c19e8f8` |
| `drivers/gpu/drm/amd/amdgpu/vpe_6_1_fw_if.h` | header | `MIT` | 7911 | `49a736e40ae34d6f89cbeffcf47dca0daddb08d3ed962d919f7b7249cf9c9e32` |
| `drivers/gpu/drm/amd/amdkfd/kfd_crat.h` | header | `GPL-2.0 OR MIT` | 8984 | `b696c77856caed96e2c1bf93618b0cd153d5ad365103c0450fa3db52c948433b` |
| `drivers/gpu/drm/amd/amdkfd/kfd_topology.h` | header | `GPL-2.0 OR MIT` | 5841 | `0fdbfa25304ff4b79e7a092cec6027807e491f7fe021fb6711ab8b11c8a63180` |
| `drivers/gpu/drm/amd/display/amdgpu_dm/amdgpu_dm.h` | header | `MIT` | 32293 | `9b21a5333fc1eae263292e7e5513181f17e53211860e8d92c416d9db827827b0` |
| `drivers/gpu/drm/amd/display/amdgpu_dm/amdgpu_dm_connector.h` | header | `MIT` | 9574 | `12374bdd979c62d558f0a3e9d9f6ae554a75e220a9d229a7e56b3d2a6784cdf3` |
| `drivers/gpu/drm/amd/display/amdgpu_dm/amdgpu_dm_crc.h` | header | `MIT` | 5158 | `b0d71cf2a373e455aae9bac530b2c07dfb1c049afe2559d638e561dea49f07ee` |
| `drivers/gpu/drm/amd/display/amdgpu_dm/amdgpu_dm_irq_params.h` | header | `MIT` | 1858 | `163c5ed96b07c7b4118336f28a7a062ad508c1d4a13bb395199a3f46ce4f3acd` |
| `drivers/gpu/drm/amd/display/amdgpu_dm/amdgpu_dm_ism.h` | header | `MIT` | 5460 | `e0a581cd5fafb18b9ec9975a8fdf92394d20fa29af26f953998a932993cdea4f` |
| `drivers/gpu/drm/amd/display/amdgpu_dm/dc_fpu.h` | header | `MIT` | 2118 | `d0d73749c3802a1f45a91bcaa9e340dc95511b923f5f5898f8212e747d1a85aa` |
| `drivers/gpu/drm/amd/display/dc/dc_ddc_types.h` | header | `MIT` | 5014 | `4fbfe303430d9d2a08873c474efec99770c8185f9c4b6a7570029e18ce9f894d` |
| `drivers/gpu/drm/amd/display/dc/dc_dp_types.h` | header | `MIT` | 42080 | `c551d8a21ce2171189d17da8467bb02a7ad2dc22b5e80686da263fab9ded5b26` |
| `drivers/gpu/drm/amd/display/dc/dc_hdmi_types.h` | header | `MIT` | 6744 | `0bab1eb048ad28c26641b1a4502d5449c625419ee19ff6fb1b4eb0ad3ca11a67` |
| `drivers/gpu/drm/amd/display/dc/dc_hw_types.h` | header | `MIT` | 33617 | `b3dce150852433fc03bf927f2f0747bf278b27ae2a05ca7f819388851578507b` |
| `drivers/gpu/drm/amd/display/dc/dc_types.h` | header | `MIT` | 43728 | `05a8e1c7122f5094e323126752dea67813d799090b18ecba17c8bbfe46a3c3a1` |
| `drivers/gpu/drm/amd/display/dc/dm_cp_psp.h` | header | `MIT` | 1858 | `38c73cfcab47f1ca0f11ca323c0901de9a605a06603c34c644ee6e0d6bb8de4a` |
| `drivers/gpu/drm/amd/display/dc/dm_pp_smu.h` | header | `MIT` | 9497 | `86299af17b4da6bb71ffb3d4179bafe4e8dfcf2a529c8cc1e07a9314fc3b9f23` |
| `drivers/gpu/drm/amd/display/dc/dm_services.h` | header | `MIT` | 9891 | `11e3302f7aa4ce104a8eb0efbf3b95eb7890fb03a84dae65b73966e5d3da2517` |
| `drivers/gpu/drm/amd/display/dc/dm_services_types.h` | header | `MIT` | 7507 | `a7d6235b66871364ac1a7719fc119d3634eed17fae7f67e27ef958bd65eeed25` |
| `drivers/gpu/drm/amd/display/dc/irq_types.h` | header | `MIT` | 6592 | `10dd7afa49e6d5a697c0728c5bb835ac2abd1eb947c212c9b7450d725b483c7d` |
| `drivers/gpu/drm/amd/display/dc/os_types.h` | header | `MIT` | 2832 | `21db11053a1a37766eb3e200796caff45c7fafebff5a0f0dbe1384727090da02` |
| `drivers/gpu/drm/amd/display/include/dal_types.h` | header | `MIT` | 2019 | `5e0c2aea418e68541bc6de0a30536289b1248aa853cd78a82fbfdf1882f648a5` |
| `drivers/gpu/drm/amd/display/include/fixed31_32.h` | header | `MIT` | 11663 | `dc33f8df7929cc8efad6e625700f12829a1be870d2ad50977e9d48fa9c5f24a0` |
| `drivers/gpu/drm/amd/display/include/grph_object_ctrl_defs.h` | header | `MIT` | 12588 | `e52eefcf7d642fef61a53b5e1f8817d25a9c36c949dbe46ef145f0c4372a679e` |
| `drivers/gpu/drm/amd/display/include/grph_object_defs.h` | header | `MIT` | 5717 | `ef112a3b1338225c65f1117a70e528ecb3367b85859244279e63807fbdba4ead` |
| `drivers/gpu/drm/amd/display/include/grph_object_id.h` | header | `MIT` | 8358 | `4b02583978ce86eb4022aa02c88ace41ce753bfe8a3456a77a9e8df7aab354ca` |
| `drivers/gpu/drm/amd/display/include/link_service_types.h` | header | `MIT` | 9040 | `f1e138126b3933c8ab9581aa2604b57fde389cf9163e712fa1c38b3a553eaf61` |
| `drivers/gpu/drm/amd/display/include/logger_interface.h` | header | `MIT` | 4154 | `7b5ec0b1da71c597942ee21a63050401d89ca276660c0bc2803b546f348e4b5b` |
| `drivers/gpu/drm/amd/display/include/logger_types.h` | header | `MIT` | 4282 | `4703f67d96f59e420204bf7882b0f5c473bba37803cf93aac87ac56556fa6ee1` |
| `drivers/gpu/drm/amd/display/include/signal_types.h` | header | `MIT` | 5049 | `df6c423456158ebf618188281fbc567f99957f3f3d3b65d76d6ad211903fbb1d` |
| `drivers/gpu/drm/amd/display/modules/inc/mod_freesync.h` | header | `MIT` | 4394 | `22eaa2c7ba848f87dfff083933e0da391a297b2ba7c75776843a2e3decbfeb87` |
| `drivers/gpu/drm/amd/display/modules/inc/mod_info_packet.h` | header | `MIT` | 2642 | `f1d27f4f37cb86fd165f113dd8bd0da468f4633ae7fb38a67cc80b80b5437d52` |
| `drivers/gpu/drm/amd/display/modules/inc/mod_info_packet_types.h` | header | `MIT` | 1527 | `047f16a32019e8996f6e43b8858f17a7ec889172244e95bd474feb774dfd0696` |
| `drivers/gpu/drm/amd/display/modules/inc/mod_shared.h` | header | `MIT` | 3369 | `12aab00b79139282a1c71057d97d43fcafa3b1fd641709d078e140baa3a2e624` |
| `drivers/gpu/drm/amd/include/amd_cper.h` | header | `MIT` | 7358 | `1306e2686501c56c9ae1d20e46e84fc6b1cde2b4d43e34938016642cc7867d0e` |
| `drivers/gpu/drm/amd/include/amd_pcie.h` | header | `MIT` | 4277 | `29fe4042b597af13e02eb6f86f823b6a2f4fc113aee11a699ca260a5873aa0f6` |
| `drivers/gpu/drm/amd/include/amd_shared.h` | header | `MIT` | 16448 | `8d139d5ca40b769594fb26c8df3decff11f17384113382459366f17e1104511f` |
| `drivers/gpu/drm/amd/include/amdgpu_ptl.h` | header | `MIT` | 2493 | `d7020ea3599c8db4ad0b735502fb3f101406d9ba85ac865eb45876f74377ee28` |
| `drivers/gpu/drm/amd/include/amdgpu_reg_state.h` | header | `MIT` | 4377 | `3aec6d96ed6b6496e3ecfbe4d2f1189b197964c8ac7992be223dd25d324ae5fc` |
| `drivers/gpu/drm/amd/include/asic_reg/athub/athub_3_0_0_offset.h` | header | `MIT` | 25632 | `6f2bedf316f7c2bc1c877697bf809024b54ed04d656dfba0070a7506009a4643` |
| `drivers/gpu/drm/amd/include/asic_reg/athub/athub_3_0_0_sh_mask.h` | header | `MIT` | 133669 | `24b0d172b79b0fa41ac4fcf4b3904fe41109545eeda5c0db55cdb49ad71ce52e` |
| `drivers/gpu/drm/amd/include/asic_reg/dcn/dcn_3_2_0_offset.h` | header | `MIT` | 1503643 | `cd1fac43f963988cb4c3a6daf908418d6fecb57cf2330b3dc24d155284a1e9a0` |
| `drivers/gpu/drm/amd/include/asic_reg/dcn/dcn_3_2_0_sh_mask.h` | header | `MIT` | 24009174 | `6138d7fd72cefa7caf67d07dedadd35db471bae1421bfa60be7cdca5e42266ac` |
| `drivers/gpu/drm/amd/include/asic_reg/gc/gc_11_0_0_default.h` | header | `MIT` | 546818 | `268feb4eb12e0d391a848a399ddcff99bec6119c76a1098840182bac73191617` |
| `drivers/gpu/drm/amd/include/asic_reg/gc/gc_11_0_0_offset.h` | header | `MIT` | 1236425 | `a2394677509a3415a9e6307d876cae9cd654a99275ab40b3027d983da26801f2` |
| `drivers/gpu/drm/amd/include/asic_reg/gc/gc_11_0_0_sh_mask.h` | header | `MIT` | 4345221 | `83dd0060886da2927e3f722b992af208e4d41999b0740123a770a6561f060c94` |
| `drivers/gpu/drm/amd/include/asic_reg/hdp/hdp_5_2_1_offset.h` | header | `MIT` | 21447 | `654ea570fc36e2573f37092b5d87216c4d92792aa54822db9467ababdf213ab8` |
| `drivers/gpu/drm/amd/include/asic_reg/hdp/hdp_5_2_1_sh_mask.h` | header | `MIT` | 69680 | `b031399e440f50005978dfdbde3bae0658a9c052d8e9f5399217abf2194240ba` |
| `drivers/gpu/drm/amd/include/asic_reg/hdp/hdp_6_0_0_offset.h` | header | `MIT` | 20579 | `806a2c1cc80813d22b9ec25da9af8ca9d4a7eb7c0fc5ec0f62d1ea25ae256c72` |
| `drivers/gpu/drm/amd/include/asic_reg/lsdma/lsdma_6_0_0_offset.h` | header | `MIT` | 40337 | `d1195aa7eaab0ed9c6781617a02d55a7350032c6a7dd4285efa55c5862241d04` |
| `drivers/gpu/drm/amd/include/asic_reg/lsdma/lsdma_6_0_0_sh_mask.h` | header | `MIT` | 150984 | `291a4e38db8daacfe6fd6da654f96c13e8e6bcf39a8df635979f0893582cdaa5` |
| `drivers/gpu/drm/amd/include/asic_reg/mmhub/mmhub_3_0_1_offset.h` | header | `MIT` | 182216 | `4789eae398f91beb7a59c3a23b1938dd1423ffb78e6bcf6ae84d35dc961a9cb2` |
| `drivers/gpu/drm/amd/include/asic_reg/mmhub/mmhub_3_0_1_sh_mask.h` | header | `MIT` | 804384 | `55e179a3a3f2d96210ef1555020aa7f40f41eda224841c0d408e0dd461457833` |
| `drivers/gpu/drm/amd/include/asic_reg/mp/mp_13_0_0_offset.h` | header | `MIT` | 46804 | `4a13a703b649d4f323928c00e57de91571f4aea087c60c93d90353054a513d51` |
| `drivers/gpu/drm/amd/include/asic_reg/mp/mp_13_0_2_offset.h` | header | `MIT` | 41320 | `125a2b4d33e97b8a4a8bd1d9d3622582544d03285b733b5e5a1ca3fbf91e2f38` |
| `drivers/gpu/drm/amd/include/asic_reg/mp/mp_13_0_2_sh_mask.h` | header | `MIT` | 53262 | `f8dd23d812a6c34b55c39e6668ea5869e4c20f18ff1e81e2e40bec405a8a7cb0` |
| `drivers/gpu/drm/amd/include/asic_reg/mp/mp_13_0_4_offset.h` | header | `MIT` | 41040 | `83605dd3a520cfd64f919509230e1e27d275f0921ca730460fa188e0c50bad9a` |
| `drivers/gpu/drm/amd/include/asic_reg/mp/mp_13_0_4_sh_mask.h` | header | `MIT` | 49619 | `232c2baf24c14b5da5f46a8c6682ac02f967cb5708b1bbec52b28f255e87e5f0` |
| `drivers/gpu/drm/amd/include/asic_reg/nbio/nbio_7_7_0_offset.h` | header | `MIT` | 3218389 | `288486768cfd3155fc0f48734f40f20fffeefb958b71219ce9f060432e34a274` |
| `drivers/gpu/drm/amd/include/asic_reg/nbio/nbio_7_7_0_sh_mask.h` | header | `MIT` | 16730577 | `3edf24742c095b76d5a504347e15431fc9ef285683d5876c4545c8d2764ece64` |
| `drivers/gpu/drm/amd/include/asic_reg/oss/osssys_6_0_0_offset.h` | header | `MIT` | 26884 | `f10bdeaba9c30c062b96e34cd0af04d9e234b3822e2f175153a70e2bd2503307` |
| `drivers/gpu/drm/amd/include/asic_reg/oss/osssys_6_0_0_sh_mask.h` | header | `MIT` | 101909 | `68167e52369e0a00b30dd3bae62f7ffcf6bd1bd859aadc84b30c21b6b1ce7a16` |
| `drivers/gpu/drm/amd/include/asic_reg/smuio/smuio_13_0_2_offset.h` | header | `MIT` | 53441 | `389b7c86c983714774b6ac11dd50a5d23a59e02046ca0c959b65274f80d7396d` |
| `drivers/gpu/drm/amd/include/asic_reg/smuio/smuio_13_0_2_sh_mask.h` | header | `MIT` | 111582 | `8370233190791586b098b58ff443630ae122c39768a0c83090105955761eb625` |
| `drivers/gpu/drm/amd/include/asic_reg/smuio/smuio_13_0_6_offset.h` | header | `MIT` | 51857 | `1669701f03ef51898dd3b417417fb3932518e8b76eed618ac1b70223ff275982` |
| `drivers/gpu/drm/amd/include/asic_reg/smuio/smuio_13_0_6_sh_mask.h` | header | `MIT` | 112800 | `35ecf970104100a2192134d1e7a1e3ac31f7ac5d60bb834866e53660e77ba742` |
| `drivers/gpu/drm/amd/include/asic_reg/thm/thm_13_0_2_offset.h` | header | `MIT` | 35348 | `fad4fcad41b654a4604c87af6bf4aeab7970a62daf2468363d819e2e9e9c6141` |
| `drivers/gpu/drm/amd/include/asic_reg/thm/thm_13_0_2_sh_mask.h` | header | `MIT` | 135657 | `29442ed57039619af396db1e3eaeb3700e1777557b335d74bec71a0d5f0b324f` |
| `drivers/gpu/drm/amd/include/atom-types.h` | header | `MIT` | 1430 | `ca242c70b270fa2fe3e182dce87e7838fe909c44ec8ddefd0df546b1f851e223` |
| `drivers/gpu/drm/amd/include/atombios.h` | header | `MIT` | 461344 | `2f543d5518d0a2bfd3a20c0220faac6edf1f1023279c952d503edffc02667dc0` |
| `drivers/gpu/drm/amd/include/atomfirmware.h` | header | `MIT` | 176062 | `b389f8aed3dc383b9a3273bb7ea2c46234c48febe1e00d35405821ae2d6fee97` |
| `drivers/gpu/drm/amd/include/atomfirmwareid.h` | header | `MIT` | 3259 | `9e6bd22e466b4b0d608a61ffb9a424c1b8fcf8b9430fefa2b8671ef356387817` |
| `drivers/gpu/drm/amd/include/cgs_common.h` | header | `MIT` | 5588 | `aa104e8465ca6a447315fd0658c6951ca019945af5b68d8aaee90e1b890a5bee` |
| `drivers/gpu/drm/amd/include/dm_pp_interface.h` | header | `MIT` | 5291 | `e42241735b6b2dc06c0ec7565720a47a9ead041ef6fcb4401d31e59551ab8734` |
| `drivers/gpu/drm/amd/include/ivsrcid/gfx/irqsrcs_gfx_11_0_0.h` | header | `MIT` | 5802 | `c1916f7b6f1d316dfec85f7b1e8fd5dd9a9a07ace348d50fe828ff41a4fa0678` |
| `drivers/gpu/drm/amd/include/ivsrcid/vmc/irqsrcs_vmc_1_0.h` | header | `MIT` | 1756 | `dfd9bd398a623299a2af4b68e6dc53cc99e23b4f764c92592668e7fa47f2f8ea` |
| `drivers/gpu/drm/amd/include/kgd_kfd_interface.h` | header | `MIT` | 11848 | `d6d02a953056b71f74695d1e8a6329fb9ba428c49f8ff490b230a4c2f669f5b8` |
| `drivers/gpu/drm/amd/include/kgd_pp_interface.h` | header | `MIT` | 56448 | `1a9f13c25a0973e2e076edae8d1bd7fa4aa6e6a541a5fbec509a8b19c54ef333` |
| `drivers/gpu/drm/amd/include/mes_v11_api_def.h` | header | `MIT` | 20590 | `896eded145083b9447a9e5f2153ba330478f6b7f948b78ee2246cb6397af76d0` |
| `drivers/gpu/drm/amd/include/navi10_enum.h` | header | `MIT` | 900762 | `26bf943bd92a5282814385cf80f3c7ced99ba0c534ae1b932d1bf4293fa2feed` |
| `drivers/gpu/drm/amd/include/pptable.h` | header | `MIT` | 27512 | `a3f907e51ad17ce79300ddb7498c0813e929f3fd1afad0817a558d83c3e4be90` |
| `drivers/gpu/drm/amd/include/soc15_ih_clientid.h` | header | `MIT` | 3902 | `9797586db00d3d6e0b080032a40b94e266f4290816164d2638602fbf12541ecd` |
| `drivers/gpu/drm/amd/include/soc_v1_0_ih_clientid.h` | header | `MIT` | 2046 | `38e89c9097bc580feb143ec44e293b0ccb30bfbdc81bcea9841a7295698bae15` |
| `drivers/gpu/drm/amd/include/v10_structs.h` | header | `MIT` | 47343 | `907f1822aae243e49cf1565c46262e0b6064bed678553d497250382759a90059` |
| `drivers/gpu/drm/amd/include/v11_structs.h` | header | `MIT` | 60428 | `03ea40b254f02f054166b028b500c8b9e618daad24bb19ea85eaa8956ba2a38d` |
| `drivers/gpu/drm/amd/pm/inc/amdgpu_dpm.h` | header | `MIT` | 21769 | `55289b7aea323b7693c841713d0eff0499dd1559f09b2c91cf7a85ee4818ea71` |
| `drivers/gpu/drm/amd/pm/swsmu/inc/amdgpu_smu.h` | header | `MIT` | 62044 | `572933fcb82ce1054ea5b76774252462b70f1ec9c9edf0a03da313d9460dbfd4` |
| `drivers/gpu/drm/amd/pm/swsmu/inc/pmfw_if/smu13_driver_if_v13_0_4.h` | header | `MIT` | 9939 | `3b0f2ef64e6d297f975f6b1dda57b384bcdcfb58cd9396f4a9fa2474159dd81a` |
| `drivers/gpu/drm/amd/pm/swsmu/inc/pmfw_if/smu_v13_0_4_pmfw.h` | header | `MIT` | 5515 | `e42f938b7cd1746e5fe45f43c2a6b7bdc5cee7e4f54bc673ec6fc6b6034eb926` |
| `drivers/gpu/drm/amd/pm/swsmu/inc/pmfw_if/smu_v13_0_4_ppsmc.h` | header | `MIT` | 7193 | `6837e9a7974f26bb3c27ab009d4be4e815440f00f3d56cfdabf1a8b03e12b7d5` |
| `drivers/gpu/drm/amd/pm/swsmu/inc/smu_types.h` | header | `MIT` | 23873 | `c7d22db3c3cc5757994e397f58966ef467111af418bf1484334e54bc2128cfb9` |
| `drivers/gpu/drm/amd/pm/swsmu/inc/smu_v13_0.h` | header | `MIT` | 9185 | `b370c9de04505158ada5a8737d250c0b8f02c948e0e11787ee61ea1715b8e259` |
| `drivers/gpu/drm/amd/pm/swsmu/smu13/smu_v13_0.c` | block-source | `MIT` | 67437 | `a7f07d1948146d60f3df68d9f2c6154912a018292bb38a8bca753775017a670e` |
| `drivers/gpu/drm/amd/pm/swsmu/smu13/smu_v13_0_4_ppt.c` | block-source | `MIT` | 34107 | `73cef457125c8f2880ffd7fb406875cc26733d19a71c6007f13dfe897a829817` |
| `drivers/gpu/drm/amd/pm/swsmu/smu13/smu_v13_0_4_ppt.h` | header | `MIT` | 1270 | `ddb287a4ec5e92b1a62f536dfa1e5aa6d71edf8cd54fc4641cfd5f9f06dcbac3` |
| `drivers/gpu/drm/amd/pm/swsmu/smu_cmn.c` | block-source | `MIT` | 43229 | `d1f5c01be1a239ec87313195c9b6a0692ebdacb92fafb075742c445f404820b3` |
| `drivers/gpu/drm/amd/pm/swsmu/smu_cmn.h` | header | `MIT` | 12885 | `acf88ddb6410560eceb99ed57157e8ee927089409982e26a8c1228aad858bb6d` |
| `include/drm/amd_asic_type.h` | header | `MIT` | 2409 | `cea577df48a684246ef00d887350d42b9fa5048b9135ae5e8e93dc9eb94a7809` |
| `include/uapi/drm/amdgpu_drm.h` | header | `MIT` | 53006 | `ac7f6dae44b224f34591152123fbf2047d3486c35d39f3eb818a96ea47a6462a` |
| `include/uapi/drm/drm.h` | header | `MIT` | 47450 | `51fb1105a52c2085e6bdf4d6a3be347dfe8097d2375d8720d63106cc59f3fb6b` |
| `include/uapi/drm/drm_fourcc.h` | header | `MIT` | 84753 | `32ea51cd5b08644911fe4850cf15c1b31bfed7da0834087b371c2c6f9828c0c7` |
| `include/uapi/drm/drm_mode.h` | header | `MIT` | 50021 | `cfa0f3dff969178ec1f30abcb2072feb1a0b9f3aabb55580f3b08a77fd13e1e8` |
