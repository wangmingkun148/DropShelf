# 代码签名与上架 winget

代码签名和 winget 发布需要维护者自备证书或账号。仓库已预留接入配置，未配置时发布流程不受影响。

Windows 安装包、便携版及 winget 提交均基于 `native/` 下的 C 实现：`installer/Build-Installer.ps1` 先调用 `native/build.ps1` 编译静态链接运行库的单文件 `DropShelf.exe`（无需 .NET 或 VC++ 运行库），输出到 `artifacts\win-x64`，再交由 Inno Setup 打包。构建环境需具备 Visual Studio 2022 或 Build Tools 的 C++ 工具链（`windows-latest` 已自带）。

## 代码签名

未签名的可执行文件首次运行会触发 Windows SmartScreen 提示，签名后提示会逐步减少（新证书通常仍需积累一定下载量）。

`installer/Build-Installer.ps1` 支持通过环境变量 `DROPSHELF_SIGN_COMMAND` 接入签名命令，命令中的 `{file}` 会替换为待签文件路径，按 PowerShell 语法执行，依次对 `DropShelf.exe`、`卸载 DropShelf.exe` 和安装包签名；未设置则跳过。

```powershell
# 本地签名示例（硬件令牌或本机证书存储）
$env:DROPSHELF_SIGN_COMMAND = 'signtool sign /fd SHA256 /tr http://timestamp.digicert.com /td SHA256 /a "{file}"'
.\installer\Build-Installer.ps1
```

在 GitHub Actions 中配置签名：

- 在仓库的 **Settings → Secrets and variables → Actions → Variables** 添加 `SIGN_COMMAND`。
- 若使用 Azure Trusted Signing，可在 **Secrets** 中配置 `AZURE_TENANT_ID`、`AZURE_CLIENT_ID` 和 `AZURE_CLIENT_SECRET`，`release.yml` 会透传给签名命令；不用则留空。

常见证书方案（政策与费用以各官网为准）：

- **SignPath Foundation**：面向开源项目的免费签名服务，需申请审核。采用上传构件远程签名模式，需按其文档在 `release.yml` 中增加对应步骤，不走上述本地钩子。
- **Azure Trusted Signing**：按月订阅并需身份核验，可配合 `signtool` 插件直接使用 `SIGN_COMMAND`。
- **商业代码签名证书**：现多存放于硬件令牌或云端 HSM，适合本地构建时通过 `DROPSHELF_SIGN_COMMAND` 签名。

注意 Inno Setup 自动生成的 `unins000.exe` 不经过上述钩子，若需一并签名，请在 `DropShelf.iss` 中配置 `SignTool`。启用正式签名后，记得更新 README 中关于“未签名”的提示。

## winget

首次上架需手动提交一次：

1. 发布 Release，取得安装包直链：`https://github.com/<owner>/<repo>/releases/download/v<版本号>/DropShelf-Setup-<版本号>.exe`。
2. 安装 [wingetcreate](https://github.com/microsoft/winget-create)，运行 `wingetcreate new <安装包链接>`，按提示确认包标识（如 `Publisher.DropShelf`）、名称与 MIT 许可证。
3. 提交后会在 `microsoft/winget-pkgs` 创建 PR，等待审核合入。

首次合入后，可在仓库配置自动更新：

- **Variables** 添加 `WINGET_PACKAGE_ID`（首次提交的包标识）。
- **Secrets** 添加 `WINGET_TOKEN`（具备 `public_repo` 权限的 GitHub PAT）。

配置完成后，推送 `v` 开头标签时 `release.yml` 末尾会自动执行 `wingetcreate update ... --submit`；该步骤失败不会阻断 Release 文件发布，可根据 Actions 日志手动补交。

## Linux 产物

推送发布标签时，`release.yml` 中的 `linux` 任务会在 Arch Linux 容器内编译，并运行 `linux/package-formats.sh` 生成 `DropShelf-<版本号>-x86_64.AppImage` 与 `dropshelf-<版本号>-1-x86_64.pkg.tar.zst` 附加到同一个 Release。CI 目前只构建 `x86_64`；如需 `deb`、`rpm`、便携 `tar.gz` 或 `aarch64` 包，可在对应环境下运行 `linux/package-formats.sh`、`linux/package.sh` 或 `linux/PKGBUILD`。
