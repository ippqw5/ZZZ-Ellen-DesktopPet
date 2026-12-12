# 艾莲桌宠 Android 版

校服艾莲以 3D 悬浮窗显示在 Android 桌面上，完全离线运行，支持：

- **动作与物理**：四段站立待机轮播（`campus` / `relaxed` / `thinking` / `curious`）、单指拖动拎起（`drag`）及动态相机取景、VRM 0.x 弹簧骨骼物理（尾巴摆动、13 组裙摆链与腿部碰撞体防穿模）。
- **手势与持久化**：单指拖动移动并拎起、双指捏合放大/缩小（`0.55×`–`2.0×`），位置、缩放比例、语音开关与渲染模式自动保存。
- **事件语音与口型同步**：内置中文事件语音，支持轻触艾莲、单指拎起与待机切换触发，播放时同步驱动 `あ/い/う/え/お` 口型，可在主界面随时开关。
- **普通 / 增强渲染模式**：支持在主界面实时切换「普通」（轻量原生材质）与「增强」（桌面版同款 ZZZ 校服着色：冷色阴影、丝袜与金属 MatCap、脸部 SDF 光照、LUT 与轮廓描边）。
- **省电与后台控制**：锁屏或熄屏时自动暂停渲染与语音，解锁后恢复。

## 构建与安装

需要 JDK 17、Android SDK Platform 35、Build-Tools 35.0.0 和 Node.js 22 或更新版本。将 `JAVA_HOME` 指向 JDK，将 `ANDROID_HOME` 指向 Android SDK。

将 Windows 版资源中的 `assets/` 目录复制到仓库根目录。构建需要 `ellen/models/standing/School.glb`、`ellen/textures/school/` 下的校服材质贴图、`ellen/textures/shared/` 下的脸部光照图和金属 MatCap、`ellen/textures/stockings/MatCap.png`，以及 `ellen/voices/` 下的中文事件语音与映射文件。色彩 LUT 随仓库提供。

在仓库根目录用 PowerShell 构建并安装。

```powershell
npm --prefix android/renderer ci
npm --prefix android/renderer run build
.\android\gradlew.bat -p android assembleDebug
adb install -r android/app/build/outputs/apk/debug/app-debug.apk
```

如果 `assets/` 在另一个工作树，将它的绝对路径传给资源构建命令。

```powershell
npm --prefix android/renderer run build -- --assets 'D:/path/to/assets'
```

macOS 和 Linux 使用 `sh android/gradlew -p android assembleDebug` 构建 APK。APK 内置站立模型、渲染器、材质贴图、色彩 LUT 及事件语音，安装后可以离线运行。

## 使用

1. 在 Android 8.0 或更新的设备上打开「艾莲桌宠」。设备需要支持 WebGL 2 的 Android System WebView。
2. 轻触「允许悬浮窗」，在系统设置中允许「艾莲桌宠」显示在其他应用上层。
3. 返回应用并轻触「显示艾莲」。回到桌面或切换应用，单指拖动可拎起移动艾莲，双指捏合可缩放大小，轻触可触发事件语音。
4. 在应用主界面可随时开关「事件语音」或实时切换「普通 / 增强」渲染效果；在应用或通知栏轻触「隐藏艾莲」即可关闭悬浮窗（Android 13 及以上可在首次显示时允许通知以使用通知栏按钮）。

点击「设置与调试」右上角的「版本信息」，可查看 APK 版本、作者与 GitHub 仓库，也可以手动检查 Android 正式版更新。

悬浮窗紧贴模型，窗口范围内用于交互，窗口范围外的触摸由下方的应用接收。
