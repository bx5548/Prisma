$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
$work = Join-Path $env:TEMP ("PrismaSDK-" + [guid]::NewGuid())
New-Item -Type Directory $work | Out-Null
function Get-ReferencePackage($id,$version) {
    $zip = Join-Path $work "$id.zip"
    $folder = Join-Path $work $id
    Invoke-WebRequest -UseBasicParsing "https://api.nuget.org/v3-flatcontainer/$id/$version/$id.$version.nupkg" -OutFile $zip
    Expand-Archive -LiteralPath $zip -DestinationPath $folder
    return $folder
}
try {
    $cxx = "x86_64-w64-mingw32-clang++"
    $triple = "x86_64-pc-windows-gnullvm"
    $cargoArgs = @('--manifest-path','truehd/Cargo.toml','--release','--locked','--target-dir',"$work/rust")
    $oldPath = $env:Path
    try {
        # Keep LLVM-MinGW's gcc alias out of the Rust host linker search.
        $llvmBin = Split-Path (Get-Command $cxx).Source
        $env:Path = (($oldPath.Split(';') | Where-Object { $_.TrimEnd('\') -ne $llvmBin }) -join ';')
        cargo test @cargoArgs
        if ($LASTEXITCODE) {throw 'Erro nos testes de TrueHD.'}
        cargo build @cargoArgs --target $triple
        if ($LASTEXITCODE) {throw 'Erro ao compilar o decodificador TrueHD.'}
    } finally { $env:Path = $oldPath }
    if (Test-Path -LiteralPath '../libmpv-2.dll') { Copy-Item -LiteralPath '../libmpv-2.dll' -Destination . }
    if (!(Test-Path -LiteralPath 'libmpv-2.dll')) { throw 'Coloque a biblioteca libmpv-2.dll x64 do pacote ao lado de build.ps1.' }
    & $cxx -std=c++17 -O2 -Wall -Wextra -static -shared -s -o Prisma.Engine.dll engine/Engine.cpp "$work/rust/$triple/release/libprisma_truehd.a" -lwinhttp -lntdll -luserenv -lws2_32 -ldbghelp -lsynchronization -lbcrypt -lcrypt32 -lmfplat -lmf -lmfuuid -lmfreadwrite -ld3d11 -ldcomp -ldxgi -luuid -lole32 -loleaut32 -lpropsys -luser32 -lshlwapi
    if ($LASTEXITCODE) {throw 'Erro ao compilar o motor.'}
    & $cxx -std=c++17 -static -o "$work/VisionTest.exe" engine/VisionTest.cpp
    if ($LASTEXITCODE) {throw 'Erro ao compilar o teste.'}
    & "$work/VisionTest.exe"
    if ($LASTEXITCODE) {throw 'Erro nos testes do motor.'}
    & $cxx -std=c++17 -static -o "$work/AudioTest.exe" engine/AudioTest.cpp -lole32 -luuid -lpropsys
    if ($LASTEXITCODE) {throw 'Erro ao compilar os testes de áudio.'}
    & "$work/AudioTest.exe"
    if ($LASTEXITCODE) {throw 'Erro nos testes de áudio.'}
    Copy-Item -LiteralPath 'libmpv-2.dll' -Destination $work
    & $cxx -std=c++17 -static -o "$work/MpvTest.exe" engine/MpvTest.cpp -lole32 -luuid -lpropsys -lshlwapi -lcrypt32
    if ($LASTEXITCODE) {throw 'Erro ao compilar o teste de libmpv.'}
    & "$work/MpvTest.exe"
    if ($LASTEXITCODE) {throw 'Erro ao carregar o libmpv do pacote.'}
    $framework = Get-ReferencePackage microsoft.netframework.referenceassemblies.net48 1.0.3
    $web = Get-ReferencePackage microsoft.web.webview2 1.0.2903.40
    $net = "$framework/build/.NETFramework/v4.8"
    $libs = "$net,$net/Facades,$web/lib/net462"
    $refs = 'mscorlib.dll,System.dll,System.Core.dll,System.Drawing.dll,System.Windows.Forms.dll,System.Web.Extensions.dll,System.Net.Http.dll,Microsoft.Web.WebView2.Core.dll,Microsoft.Web.WebView2.WinForms.dll'
    $sdk = (dotnet --list-sdks | Select-Object -Last 1)
    if ($sdk -notmatch '^([^ ]+) \[(.+)\]$') {throw 'Instale o SDK .NET 8.'}
    $compiler = Join-Path $Matches[2] "$($Matches[1])/Roslyn/bincore/csc.dll"
    $sources = @('Native.cs','Gamepad.cs','Session.cs','PlayerControls.cs','Subtitles.cs')
    dotnet $compiler -nologo -noconfig -nostdlib -target:winexe -win32icon:Prisma.ico -win32manifest:Prisma.UI.manifest -platform:x64 -optimize+ -out:Prisma.UI.exe "-lib:$libs" "-r:$refs" @sources
    if ($LASTEXITCODE) {throw 'Erro ao compilar a interface.'}
    Copy-Item "$web/lib/net462/Microsoft.Web.WebView2.Core.dll","$web/lib/net462/Microsoft.Web.WebView2.WinForms.dll","$web/runtimes/win-x64/native/WebView2Loader.dll" .
    dotnet $compiler -nologo -noconfig -nostdlib -target:exe -platform:x64 -main:SubtitlesTest -out:"$work/SubtitlesTest.exe" "-lib:$libs" "-r:$refs" @sources SubtitlesTest.cs
    if ($LASTEXITCODE) {throw 'Erro ao compilar os testes de legendas.'}
    Copy-Item Microsoft.Web.WebView2.*.dll $work
    & "$work/SubtitlesTest.exe"
    if ($LASTEXITCODE) {throw 'Erro nos testes de legendas.'}
    $env:GOOS='windows'
    $env:GOARCH='amd64'
    $env:CGO_ENABLED='0'
    & x86_64-w64-mingw32-windres -i Prisma.rc -O coff -o prisma_windows_amd64.syso
    if ($LASTEXITCODE) {throw 'Erro ao incorporar o ícone do Prisma.'}
    go test ./...
    if ($LASTEXITCODE) {throw 'Erro nos testes.'}
    go build -trimpath -buildvcs=false '-ldflags=-s -w -H windowsgui' -o Prisma.exe .
    if ($LASTEXITCODE) {throw 'Erro ao compilar o Prisma.'}
} finally {
    Remove-Item -LiteralPath $work -Recurse -Force
}
