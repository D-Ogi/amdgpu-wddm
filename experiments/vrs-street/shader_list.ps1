# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Split shader manifest for the unified benchmark (Concert + World S1..S6 + Split Concert/World Post + Crowd + SM 6.9/6.8).

$concertHlsl     = Join-Path $PSScriptRoot 'src\shaders_concert.hlsl'
$worldHlsl       = Join-Path $PSScriptRoot 'src\shaders_world.hlsl'
$postConcertHlsl = Join-Path $PSScriptRoot 'src\shaders_post_concert.hlsl'
$postDisplayHlsl = Join-Path $PSScriptRoot 'src\shaders_post_display.hlsl'
$crowdHlsl       = Join-Path $PSScriptRoot 'src\crowd.hlsl'

# Base SM 5.0 DXBC (FXC) + Vulkan 1.1 SPIR-V (glslc + spirv-val)
$shaders = @(
    # Concert (1:1 frozen parity with nagi-bench)
    @{ Name = 'VS_Fullscreen';              DxProfile = 'vs_5_0'; VkStage = 'vert'; Src = $concertHlsl },
    @{ Name = 'PS_Sky';                     DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $concertHlsl },
    @{ Name = 'VS_Scene';                   DxProfile = 'vs_5_0'; VkStage = 'vert'; Src = $concertHlsl },
    @{ Name = 'PS_Scene';                   DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $concertHlsl },
    @{ Name = 'VS_Nagi';                    DxProfile = 'vs_5_0'; VkStage = 'vert'; Src = $concertHlsl },
    @{ Name = 'PS_Nagi';                    DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $concertHlsl },
    @{ Name = 'VS_Particles';               DxProfile = 'vs_5_0'; VkStage = 'vert'; Src = $concertHlsl },
    @{ Name = 'PS_Particles';               DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $concertHlsl },

    # World S1..S6 + Shadow pass
    @{ Name = 'PS_WorldSky';                DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $worldHlsl },
    @{ Name = 'VS_WorldScene';              DxProfile = 'vs_5_0'; VkStage = 'vert'; Src = $worldHlsl },
    @{ Name = 'PS_WorldRoad';               DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $worldHlsl },
    @{ Name = 'PS_WorldScene';              DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $worldHlsl },
    @{ Name = 'VS_WorldParticles';          DxProfile = 'vs_5_0'; VkStage = 'vert'; Src = $worldHlsl },
    @{ Name = 'PS_WorldParticles';          DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $worldHlsl },
    @{ Name = 'VS_Shadow';                  DxProfile = 'vs_5_0'; VkStage = 'vert'; Src = $worldHlsl },
    @{ Name = 'PS_Shadow';                  DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $worldHlsl },

    # Lean Concert & Shared Post-Processing (zero gMotion / RoadOptics / StreetDepthMatch)
    @{ Name = 'PS_BloomExtract';            DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $postConcertHlsl },
    @{ Name = 'PS_BloomBlurH';              DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $postConcertHlsl },
    @{ Name = 'PS_BloomBlurV';              DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $postConcertHlsl },
    @{ Name = 'PS_CompactH1';               DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $postConcertHlsl },
    @{ Name = 'PS_CompactV1';               DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $postConcertHlsl },
    @{ Name = 'PS_CompactH2';               DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $postConcertHlsl },
    @{ Name = 'PS_CompactV2';               DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $postConcertHlsl },
    @{ Name = 'PS_SSSS_H';                  DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $postConcertHlsl },
    @{ Name = 'PS_SSSS_V';                  DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $postConcertHlsl },
    @{ Name = 'PS_OpticsDofMotion_Concert'; DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $postConcertHlsl },
    @{ Name = 'PS_FlareExtract';            DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $postConcertHlsl },
    @{ Name = 'PS_AnamorphicBlurH';         DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $postConcertHlsl },
    @{ Name = 'PS_AnamorphicGhosts';        DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $postConcertHlsl },
    @{ Name = 'PS_Composite_Concert';       DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $postConcertHlsl },

    # World S1..S6 Post-Processing & Display Encoding (gMotion + RoadOptics + EncodeDisplay)
    @{ Name = 'PS_OpticsDofMotion_World';   DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $postDisplayHlsl },
    @{ Name = 'PS_Composite_World';         DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $postDisplayHlsl },
    @{ Name = 'PS_Composite_WorldSimple';   DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $postDisplayHlsl },

    # Concert CPU-limited Crowd segment
    @{ Name = 'VS_Crowd';                   DxProfile = 'vs_5_0'; VkStage = 'vert'; Src = $crowdHlsl },
    @{ Name = 'VS_CrowdShadow';             DxProfile = 'vs_5_0'; VkStage = 'vert'; Src = $crowdHlsl },
    @{ Name = 'PS_CrowdCloth';              DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $crowdHlsl },
    @{ Name = 'PS_CrowdSkin';               DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $crowdHlsl },
    @{ Name = 'PS_CrowdStage';              DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $crowdHlsl },
    @{ Name = 'PS_CrowdGlow';               DxProfile = 'ps_5_0'; VkStage = 'frag'; Src = $crowdHlsl }
)

# SM 6.9 + SM 6.8 DXIL (DXC) + Vulkan 1.3 SPIR-V 1.6 (DXC -spirv + spirv-val)
$meshHlsl      = Join-Path $PSScriptRoot 'src\shaders_mesh.hlsl'
$postHlsl      = Join-Path $PSScriptRoot 'src\shaders_post_sm69.hlsl'
$postWorldHlsl = Join-Path $PSScriptRoot 'src\shaders_post_world_sm69.hlsl'
$meshShaders = @(
    @{ Name = 'AS_Nagi';                        Profile = 'as_6_9'; Src = $meshHlsl;      MeshExt = $true  },
    @{ Name = 'MS_Nagi';                        Profile = 'ms_6_9'; Src = $meshHlsl;      MeshExt = $true  },
    @{ Name = 'PS_Nagi_SM69';                   Profile = 'ps_6_9'; Src = $meshHlsl;      MeshExt = $true  },
    @{ Name = 'VS_Fullscreen_SM69';             Profile = 'vs_6_9'; Src = $postHlsl;      MeshExt = $false },
    @{ Name = 'PS_SSSS_H_SM69';                 Profile = 'ps_6_9'; Src = $postHlsl;      MeshExt = $false },
    @{ Name = 'PS_SSSS_V_SM69';                 Profile = 'ps_6_9'; Src = $postHlsl;      MeshExt = $false },
    @{ Name = 'PS_OpticsDofMotion_Concert_SM69';Profile = 'ps_6_9'; Src = $postHlsl;      MeshExt = $false },
    @{ Name = 'PS_AnamorphicGhosts_SM69';       Profile = 'ps_6_9'; Src = $postHlsl;      MeshExt = $false },
    @{ Name = 'PS_Composite_Concert_SM69';      Profile = 'ps_6_9'; Src = $postHlsl;      MeshExt = $false },
    @{ Name = 'PS_OpticsDofMotion_World_SM69';  Profile = 'ps_6_9'; Src = $postWorldHlsl; MeshExt = $false },
    @{ Name = 'PS_Composite_World_SM69';        Profile = 'ps_6_9'; Src = $postWorldHlsl; MeshExt = $false },
    @{ Name = 'PS_Composite_WorldSimple_SM69';  Profile = 'ps_6_9'; Src = $postWorldHlsl; MeshExt = $false },
    @{ Name = 'VS_Shadow_SM69';                 Profile = 'vs_6_9'; Src = $worldHlsl;     MeshExt = $false },
    @{ Name = 'PS_Shadow_SM69';                 Profile = 'ps_6_9'; Src = $worldHlsl;     MeshExt = $false }
)
