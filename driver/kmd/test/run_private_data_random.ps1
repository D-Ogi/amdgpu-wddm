# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Random private data through the real readers of the kernel driver (private_data_random_test.c), built with the address
# and undefined-behaviour sanitizers of the llvm-mingw clang of the workspace. The seed is fixed, so each run does the same.
#  -Mutation submit-length   a submission that says it is longer than the bytes of the caller is read all the same.
#  -Mutation scanout-rows    the size of the scanned-out rows is calculated in 32 bits.
#  -Mutation old-answer      the last command buffer of the view keeps what it held before the call.
#  -Mutation cross-shared    a cross-adapter record is accepted when it does not say that it is shared.
#  -Mutation surface-size    a surface is accepted when its rows do not fit in its size.
#  -Mutation type-8          a cross-adapter surface that the CPU can see is refused.
#  -Mutation nv12-odd        an NV12 surface with an odd width is accepted.
#  -Mutation pixel-bytes     a pixel of the 16-bit format has four bytes.
#  -Mutation wrong-reason    a bad scan-out request is refused with the reason of a bad flag.
#  -Mutation on-demand       a surface that only the GPU uses gets a CPU view on demand.
# Each control changes a copy of one source file under -Out, never the tree. The copies keep the two directories of the
# tree, because the headers of kmd include ../contract.
param([string]$Root=$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),[string]$Out="$Root\scratch\build\private-data-random",[ValidateSet('','submit-length','scanout-rows','old-answer','cross-shared','surface-size','type-8','nv12-odd','pixel-bytes','wrong-reason','on-demand')][string]$Mutation='',[string]$Mingw="$Root\toolchain\llvm-mingw-20261020-ucrt-x86_64\bin")
$ErrorActionPreference='Stop'
$kmd=(Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$contract=(Resolve-Path (Join-Path $kmd '..\contract')).Path
$env:TEMP=Join-Path $Root 'scratch\tmp';$env:TMP=$env:TEMP
$env:PATH="$Mingw;$env:PATH"
$copies='kmd\umd_blob.c','kmd\dcn_translate.c','kmd\gdi_admission.h','kmd\gdi_private.h','kmd\surface_format.h','kmd\surface_resource_private.h',
    'kmd\cpu_view_policy.h','contract\bc250_nv12_layout.h','contract\amdgpu_wddm_surface_format.h'
$control=@{
    'submit-length'=@('kmd\umd_blob.c','if (size != expect || len < size) return UMD_BLOB_BAD_SIZE;','if (size != expect) return UMD_BLOB_BAD_SIZE;')
    'scanout-rows' =@('kmd\umd_blob.c','if ((unsigned long long)scanoutPitch * scanoutHeight > allocSize)','if (scanoutPitch * scanoutHeight > allocSize)')
    'old-answer'   =@('kmd\umd_blob.c','for (i = 0; i < UMD_BLOB_SUBMIT_MAX_IBS; i++)','for (i = 0; i + 1 < UMD_BLOB_SUBMIT_MAX_IBS; i++)')
    'cross-shared' =@('kmd\surface_resource_private.h','if (!words[2] || (words[3]&~BC250_SURFACE_RESOURCE_CROSS_ADAPTER)!=0) return 0;','if ((words[3]&~BC250_SURFACE_RESOURCE_CROSS_ADAPTER)!=0) return 0;')
    'surface-size' =@('kmd\gdi_private.h','            Surface->Size>=size;','            size!=0;')
    'type-8'       =@('kmd\gdi_private.h','Surface->Version!=1 || Type>8 ||','Surface->Version!=1 || Type>7 ||')
    'nv12-odd'     =@('contract\bc250_nv12_layout.h','(p->Width & 1u) || (p->Height & 1u) ||','(p->Height & 1u) ||')
    'pixel-bytes'  =@('kmd\surface_format.h','if (Format==BC250_FORMAT_R5G6B5) return 2;','if (Format==BC250_FORMAT_R5G6B5) return 4;')
    'wrong-reason' =@('kmd\umd_blob.c','heap != UMD_BLOB_HEAP_VRAM) return UMD_BLOB_BAD_SCANOUT;','heap != UMD_BLOB_HEAP_VRAM) return UMD_BLOB_BAD_FLAGS;')
    'on-demand'    =@('kmd\cpu_view_policy.h','return Class == BC250_CPU_VIEW_UMD_MAPPABLE || Class == BC250_CPU_VIEW_LB7A_PLAIN;','return Class != BC250_CPU_VIEW_LEGACY;')
}
New-Item -ItemType Directory -Force "$Out\kmd","$Out\contract" | Out-Null
foreach($name in $copies){
    $code=[IO.File]::ReadAllText("$kmd\..\$name").Replace("`r`n","`n")
    if($Mutation -and $control[$Mutation][0] -eq $name){
        $live,$broken=$control[$Mutation][1,2]
        if(([regex]::Matches($code,[regex]::Escape($live))).Count -ne 1){throw "negative control ${Mutation}: its line moved"}
        $code=$code.Replace($live,$broken)
    }
    [IO.File]::WriteAllText((Join-Path $Out $name),$code)
}
$flags=@('-std=c11','-O1','-g','-Wall','-Wextra','-Werror','-Wno-unused-function','-fsanitize=address,undefined','-fno-sanitize-recover=undefined','-fno-omit-frame-pointer',"-I$Out\kmd","-I$Out\contract","-I$kmd","-I$contract","-I$contract\third_party","-I$contract\uapi-shim")
& "$Mingw\x86_64-w64-mingw32-clang.exe" @flags "$PSScriptRoot\private_data_random_test.c" "$Out\kmd\umd_blob.c" "$Out\kmd\dcn_translate.c" -o "$Out\private_data_random_test.exe"
if($LASTEXITCODE -ne 0){throw 'private data random host build failed'}
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\private_data_random_test.exe"
