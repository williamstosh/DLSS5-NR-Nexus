#Requires -Version 7.0
<#
.SYNOPSIS
Reproduces the two offline-only Frayxel 0.8.1 score variants from their audited source receipt.
.DESCRIPTION
L2 applies an N*RMS patch score throughout the real shader graph. The CUDA
variant substitutes a coarsest flow pass with CUDA scalar or WMMA through
D3D12 shared memory and fence. Offline owned queues only: this is NOT safe for
a borrowed command list containing previously unsubmitted producer work.
Wide-pan specialized coarse passes retain the L2 HLSL dispatch. The stderr
hit records identify which groups actually ran CUDA. Use FX_LAB_SCALAR=1
for the scalar control, otherwise WMMA. Does not install or package any DLL.
#>
param(
 [Parameter(Mandatory)][string]$SourceManifest,
 [string]$OutputDirectory="tmp/frayxel-full-score-$([guid]::NewGuid().ToString('N'))"
)
$ErrorActionPreference='Stop'
$root=(Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot 'project-paths.ps1')
. (Join-Path $root 'tests/test-support.ps1')
$out=Resolve-NexusProjectPath -Root $root -Path $OutputDirectory
if(!$out.StartsWith((Join-Path $root 'tmp')+'\',[StringComparison]::OrdinalIgnoreCase) -or (Test-Path -LiteralPath $out)){throw 'Use an unused project tmp output'}
$manifest=Resolve-NexusProjectPath -Root $root -Path $SourceManifest
$prior=Get-Content -LiteralPath $manifest -Raw|ConvertFrom-Json
$lockPath=Join-Path $root 'host/frayxel-source-0.8.1-lock.json'
$lock=Get-Content -LiteralPath $lockPath -Raw|ConvertFrom-Json
if($prior.sourceCommit -cne $lock.sourceCommit -or $prior.sourceLock.sha256 -ine (Get-FileHash -LiteralPath $lockPath).Hash){throw 'Locked source receipt mismatch'}
$source=Join-Path (Split-Path -Parent $manifest) 'source'
$compiler=$prior.compiler.cmake.path
if((Get-FileHash -LiteralPath $compiler).Hash -ine $prior.compiler.cmake.sha256){throw 'Compiler receipt mismatch'}
$cuda=(Resolve-Path -LiteralPath (Join-Path $root '.local/xefg-tensor/13.2')).Path
$nvcc=Join-Path $cuda 'bin/nvcc.exe'
$previous=@($env:TEMP,$env:TMP,$env:TMPDIR,$env:CUDA_CACHE_DISABLE)
New-Item -ItemType Directory -Path $out | Out-Null
Push-Location -LiteralPath $root
try{
 $env:TEMP=$env:TMP=$env:TMPDIR=$out
 $env:CUDA_CACHE_DISABLE='1'
 if([IO.Path]::GetTempPath().TrimEnd('\') -ne $out){throw 'Task temp mismatch'}
 foreach($name in 'l2','cuda'){
  $src=Join-Path $out "$name-source";$b=Join-Path $out "$name-build"
  foreach($f in $lock.files){
   if($f.path -notmatch '^[a-zA-Z0-9_./-]+$' -or $f.path.Split('/') -contains '..'){throw 'Bad source path'}
   $p=Join-Path $source $f.path;$dest=Join-Path $src $f.path
   $expected=if($f.path -eq 'native/d3d12.cpp'){$prior.patchedSource.sha256}else{$f.sha256}
   if((Get-FileHash -LiteralPath $p).Hash -ine $expected){throw "Locked source mismatch: $($f.path)"}
   New-Item -ItemType Directory -Path (Split-Path -Parent $dest) -Force | Out-Null
   Copy-Item -LiteralPath $p -Destination $dest
  }
  $rel=[IO.Path]::GetRelativePath($root,$src).Replace('\','/')
  $changes=if($name -eq 'cuda'){@('l2','cuda')}else{@('l2')}
  foreach($patch in $changes){
   $p=Join-Path $root "tests/frayxel_full_$patch.patch"
   & git apply --check "--directory=$rel" $p
   if($LASTEXITCODE){throw "Patch context mismatch $patch"}
   & git apply "--directory=$rel" $p
   if($LASTEXITCODE){throw "Patch failure $patch"}
  }
  if($name -eq 'cuda'){
   Copy-Item -LiteralPath (Join-Path $root 'tests/frayxel_coarse_tensor.cu') -Destination (Join-Path $src 'native/coarse_tensor.cu')
   Copy-Item -LiteralPath (Join-Path $root 'tests/frayxel_coarse_interop.inl') -Destination (Join-Path $src 'native/coarse_interop.inl')
   Initialize-TestBuild
   $obj=Join-Path $out 'coarse_tensor.obj'
   Push-Location -LiteralPath $out
   try{
    & $nvcc -std=c++17 -O3 -arch=sm_120 '-Xcompiler=/MD,-utf-8' -c (Join-Path $src 'native/coarse_tensor.cu') -o $obj *> (Join-Path $out 'cuda-compile.log')
    if($LASTEXITCODE){throw 'CUDA kernel compile failed'}
   } finally{Pop-Location}
   $p=Join-Path $src 'experiments/native_sdr/CMakeLists.txt'
   $s=[IO.File]::ReadAllText($p);$old='    target_link_libraries(frayxel_d3d12 PRIVATE d3d12)'
   if(!$s.Contains($old)){throw 'Missing linker context'}
   $c=$cuda.Replace('\','/');$o=$obj.Replace('\','/')
   $s=$s.Replace($old,('    target_include_directories(frayxel_d3d12 PRIVATE "'+$c+'/include")' + [char]10 + '    target_link_libraries(frayxel_d3d12 PRIVATE d3d12 "'+$c+'/lib/x64/cudart_static.lib" "'+$o+'")'))
   [IO.File]::WriteAllText($p,$s,[Text.UTF8Encoding]::new($false))
  }
  $vswhere=Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio/Installer/vswhere.exe'
  $vs=& $vswhere -latest -version '[17.0,18.0)' -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
  $toolroot=Join-Path $root '.local/shader-tools'
  foreach($tool in $lock.compiler.tools){if((Get-FileHash -LiteralPath (Join-Path $toolroot $tool.file)).Hash -ine $tool.sha256){throw 'Shader compiler mismatch'}}
  $opts=@('-S',$src,'-B',$b,'-G',$lock.compiler.generator,'-A','x64',"-DCMAKE_GENERATOR_INSTANCE=$vs","-DCMAKE_SYSTEM_VERSION=$($lock.compiler.windowsSdk)",'-DFRAYXEL_D3D12=ON','-DBUILD_TESTING=OFF',("-DFX_DXC="+(Join-Path $toolroot 'dxc.exe')))
  & $compiler @opts *> (Join-Path $out "$name-configure.log")
  if($LASTEXITCODE){throw "Configure failed $name"}
  & $compiler --build $b --config Release --target frayxel_d3d12 --parallel 4 *> (Join-Path $out "$name-build.log")
  if($LASTEXITCODE){throw "Build failed $name"}
 }
 $files=@($manifest,$lockPath,$nvcc,$PSCommandPath,(Join-Path $root 'tests/frayxel_full_l2.patch'),(Join-Path $root 'tests/frayxel_full_cuda.patch'),(Join-Path $root 'tests/frayxel_coarse_tensor.cu'),(Join-Path $root 'tests/frayxel_coarse_interop.inl'),(Join-Path $out 'l2-build/Release/frayxel_d3d12.dll'),(Join-Path $out 'cuda-build/Release/frayxel_d3d12.dll'))
 Get-FileHash -LiteralPath $files|ConvertTo-Json|Set-Content -LiteralPath (Join-Path $out 'identity.json') -Encoding utf8
 Get-Content (Join-Path $out 'identity.json')
}finally{
 Pop-Location
 $env:TEMP,$env:TMP,$env:TMPDIR,$env:CUDA_CACHE_DISABLE=$previous
}
