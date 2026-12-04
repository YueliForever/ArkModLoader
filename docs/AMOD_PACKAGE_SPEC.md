# ArkModLoader Signed `.amod` Package Format & Repository Index Specification v1 (M8.11)

`.amod` 是 ArkModLoader 的标准可验证签名 Mod 分发包格式，支持 Manifest v2 权限/依赖/`loader_api` 校验、完整载荷 SHA-256 清单、**RFC 8032 Ed25519** 数字签名以及一方/社区原生 C-ABI 扩展的安全交付。

---

## 1. `.amod` 容器布局

`.amod` 本质为标准 ZIP 归档（`STORED` 或 `DEFLATE`），要求具备以下结构：

```text
ark.replay-1.0.0.amod
├── mod.json                     # 必填：Manifest v2（manifest_version >= 2）
├── main.lua / libark_replay_ext.so / assets/...
└── AMOD-META/
    ├── package.json             # 规范化包元数据与全量载荷 SHA-256 清单
    └── signature.json           # RFC 8032 Ed25519 签名信封
```

### 1.1 `AMOD-META/package.json`

```json
{
  "amod_schema": 1,
  "id": "ark.replay",
  "name": "Ark Replay & Ghost Extension",
  "version": "1.0.0",
  "loader_api": "^1.0.0",
  "publisher": "ark.official",
  "key_id": "ark-first-party-v1",
  "native_abi": "arm64-v8a",
  "permissions": ["hud_overlay", "timeline_control", "song_select"],
  "dependencies": [],
  "files": {
    "libark_replay_ext.so": { "size": 24576, "sha256": "<64-hex>" },
    "mod.json": { "size": 312, "sha256": "<64-hex>" }
  }
}
```

### 1.2 `AMOD-META/signature.json`

签名域分离前缀固定为 `"ARK-AMOD-SIG-V1\n"`，签名消息为 `b"ARK-AMOD-SIG-V1\n" + raw_bytes("AMOD-META/package.json")`：

```json
{
  "algorithm": "ed25519",
  "key_id": "ark-first-party-v1",
  "public_key": "<64-hex Ed25519 public key>",
  "package_sha256": "<64-hex SHA-256 of AMOD-META/package.json>",
  "signature": "<128-hex canonical Ed25519 signature (S < L)>"
}
```

---

## 2. Fail-Closed 安全与信任边界

1. **零容忍篡改校验**：归档内除 `AMOD-META/{package,signature}.json` 外的所有文件必须与 `files` 表 **1:1 完全一致**（文件大小与 SHA-256 精确匹配；额外未登记文件、缺失文件或任意单比特篡改立即拒绝并销毁暂存目录）。
2. **Manifest v2/v3 一致性**：`mod.json` 必须为 Manifest v2/v3（`manifest_version >= 2`），且 `id`、`version`、`loader_api`、`permissions` 必须与已签名的 `AMOD-META/package.json` 严格一致，且 `loader_api` 必须匹配当前宿主 Lua API 版本（`1.2.0`）。
3. **原生二进制特权隔离**：
   - 普通未签名 `.zip` 导入继续通过 `SecureZipExtractor` **硬拒绝** `.so`/`.dll`/`.dylib`/ELF/DEX。
   - `.amod` 中若包含原生动态库（`.so`/`.dll`/`.dylib`），**必须**由已登记在 `AmodTrustStore` 且 `allow_native_code == true`（且未在 `amod_revocations.json` 吊销）的受信发布者公钥签名；自签名或未受信密钥签名的原生 `.amod` 一律 fail-closed 拒绝。Android 端默认要求原生 `.so` 随 APK 打包；自 `2.6.0-alpha` 起，仅在用户在内置管理器显式开启 `allow_unbundled_native_extensions`（默认 `false`）后，才允许通过 `PrivateNativeDclStore` 以 `0400` 只读权限落盘至应用私有 `native_cache/<sha256>.so` 并经 SHA-256 复验后加载。
   - DEX/APK/JAR/SH/EXE 载荷在任何情况下均禁止解包。
4. **官方服务器红线隔离**：仓库索引的 `base_url` 与每个包的 `download_url` 均经过 `AmodRepositoryIndex::is_allowed_repository_url()` 严格校验，**硬拒绝任何 `*.lowiro.com` 主机**。

---

### 本地信任锚轮换与吊销

在加载器数据根目录配置 `amod_trust.json`。`schema_version` 为 `1`，`keys` 是 `keygen` 输出的 `.pub.json` 对象数组。每个条目包含 `key_id`、`publisher`、`public_key`，可设置 `allow_native_code` 和 `allow_binding_profiles`，缺省为 `false`。新增密钥使用新 `key_id`，迁移窗口内保留两代公钥。使用相同 ID 配置彼此冲突的密钥条目会使验证失败。

在同一目录放置 `amod_revocations.json`，格式为 `{"schema_version":1,"key_ids":[],"public_keys":[]}`。`key_ids` 填写已吊销的 ID，`public_keys` 填写已知泄露公钥的 64 位十六进制值。已登记的 ID 被吊销时，其公钥也会被拒绝。保留泄露公钥条目可在旧信任锚被移除后继续拒绝该公钥。导入、检查和 Profile 安装每次读取本地文件，解析失败时拒绝本次验证。吊销影响之后的验证与安装，处理已安装的包需要在管理器中卸载或更新对应 Mod。

```powershell
ark verify example.amod --pubkey publisher-v1.pub.json --pubkey publisher-v2.pub.json --revocations amod_revocations.json
```

## 3. 仓库索引格式 (`repo_schema: 1`)

```json
{
  "repo_schema": 1,
  "repository_id": "ark.first_party",
  "name": "ArkModLoader First-Party Extensions",
  "base_url": "https://mods.example.org/ark",
  "packages": [
    {
      "id": "ark.replay",
      "name": "Ark Replay & Ghost Extension",
      "version": "1.0.0",
      "loader_api": "^1.0.0",
      "permissions": ["hud_overlay", "timeline_control", "song_select"],
      "dependencies": [],
      "native_abi": "arm64-v8a",
      "publisher": "ark.official",
      "key_id": "ark-first-party-v1",
      "download_url": "https://mods.example.org/ark/ark.replay-1.0.0.amod",
      "sha256": "<64-hex archive SHA-256>",
      "size_bytes": 28672
    }
  ],
  "signature": {
    "algorithm": "ed25519",
    "key_id": "ark-first-party-v1",
    "public_key": "<64-hex>",
    "signature": "<128-hex over 'ARK-REPO-INDEX-V1\\n' + canonical index without signature>"
  }
}
```

---

## 4. 打包与验证命令示例（交付一方扩展 `extensions/replay`）

```bash
# 1. 生成发布者 Ed25519 密钥对
python tools/amod_packager.py keygen --key-id ark-first-party-v1 --publisher ark.official --out-dir build/keys --allow-native

# 2. 将一方独立 C-ABI 扩展打包为签名 .amod
python tools/amod_packager.py pack \
  --mod-dir extensions/replay \
  --add-file libark_replay_ext.so=build/android-arm64/libark_replay_ext.so \
  --native-abi arm64-v8a \
  --key build/keys/ark-first-party-v1.priv.json \
  --out build/dist/ark.replay-1.0.0.amod

# 3. 验证签名与载荷完整性
python tools/amod_packager.py verify build/dist/ark.replay-1.0.0.amod --pubkey build/keys/ark-first-party-v1.pub.json

# 4. 生成签名仓库索引
python tools/amod_packager.py index \
  --packages-dir build/dist \
  --base-url https://mods.example.org/ark \
  --repo-id ark.first_party \
  --key build/keys/ark-first-party-v1.priv.json \
  --out build/dist/index.json
```

---

## 5. 签名 BindingProfile 分发包（`package_type: "profile"`, M9.7）

当游戏发布新版本（产生新的 GNU Build-ID / Mach-O UUID）时，无需重新编译或重发 `libarkloader.so`，可通过复用同一套 Ed25519 信任链与仓库索引发布 `package_type: "profile"` 的 `.amod` 包：

```text
ark.profile.android-arm64-831159a0-1.0.0.amod
├── profiles/android-arm64-831159a0.profile.json   # 唯一且必填的 Schema v2/v3 BindingProfile
├── profiles/android-arm64-831159a0.facts.json     # 可选：零专有字节事实快照
└── AMOD-META/
    ├── package.json                               # package_type: "profile" + profile_target
    └── signature.json                             # Ed25519 签名（须由 allow_binding_profiles == true 的受信密钥签发）
```

### 5.1 额外 Fail-Closed 约束
1. **零代码载荷白名单**：`profile` 包仅允许 `.profile.json`（严格唯一）、`.facts.json`、`.md`、`.txt`，严禁任何 `.lua`/`.so`/`.dll`/`.dylib`/`.dex`/`.jar`/`.apk` 文件，且禁止声明 `permissions` 或 `dependencies`。
2. **目标元数据 1:1 绑定**：`AMOD-META/package.json` 中的 `profile_target`（`platform`/`arch`/`build_id`/`profile_id`/`profile_file`）必须与内置 `.profile.json` 解析结果完全一致，阻断 Build-ID 伪造。
3. **独立密钥权限隔离**：必须由 `AmodTrustStore` 中明确授予 `allow_binding_profiles == true` 的受信公钥签名（即使拥有 `allow_native_code == true` 的密钥若未授权 `allow_binding_profiles` 也会被拒绝）。
4. **原子落盘与重启生效**：校验通过后由 `AmodProfileInstaller::install_profile_package()` / `ark.manager.install_profile()` 原子写入 `<profiles_dir>/<profile_id>.profile.json`，下次启动由 `BindingProfileLoader` 自动作为 `"external"` 已验证布局加载。

### 5.2 打包与索引命令示例
```bash
# 生成专门授权 Profile 分发的 Ed25519 密钥对
python tools/amod_packager.py keygen --key-id ark-profile-v1 --publisher ark.official --out-dir build/keys --allow-profiles

# 将核验完成的 Schema v3 BindingProfile 打包为签名 .amod
python tools/amod_packager.py pack-profile \
  --profile bindings/profiles/android-arm64-831159a0.profile.json \
  --facts bindings/profiles/android-arm64-831159a0.facts.json \
  --version 1.0.0 \
  --loader-api "^1.0.0" \
  --key build/keys/ark-profile-v1.priv.json \
  --out build/dist/ark.profile.android-arm64-831159a0-1.0.0.amod
```
