# supabase_vault

## 概述

supabase_vault 通过认证加密保存密码、令牌等秘密，并为授权用户提供解密视图和创建、更新接口。扩展版本为 0.3.1，使用固定 vault schema，无需安装 pgsodium。

## 限制

- 需要管理员手动将 `supabase_vault` 加入 `shared_preload_libraries`，并重启实例；实例启动时须提供有效、持久的 32 字节根密钥。缺少预加载时无法加密，根密钥输出无效时实例启动失败。
- 根密钥须与数据库数据分开受控保存和备份。丢失根密钥后无法从密文恢复秘密；更换密钥不会自动重加密已有数据。
- 解密视图采用对象级授权，不提供按行密钥隔离；获得完整解密授权的用户可以读取视图中的秘密。
- key_id 参数保留上游兼容行为，不提供完整的 pgsodium 密钥管理能力。
- A 模式创建扩展及调用时需保留空字符串语义，在 behavior_compat_options 中加入 accept_empty_str，并保留已有其他选项。
- 默认不支持删除本扩展。将 `support_extended_features` 设为 `on` 并重启实例后，若没有其他对象依赖本扩展，即可执行 `DROP EXTENSION`。

## 安装

### 准备 libsodium

编译前需准备 libsodium 1.0.20 的开发文件。可下载 [官方源码](https://download.libsodium.org/libsodium/releases/libsodium-1.0.20.tar.gz)，使用与目标数据库匹配的编译器和架构，将其构建为支持位置无关代码（PIC）的静态库。

libsodium 是插件自己的外部编译依赖，不属于 openGauss 三方包，构建过程不会自动下载。安装目录应包含 `include/sodium.h` 和 `lib/libsodium.a`，通过下面的 Make 参数 `SODIUM_ROOT` 指定该目录。libsodium 静态链接到 supabase_vault.so，部署时无需独立的 libsodium 动态库；更新依赖后需重新编译插件。

### 编译插件

编译环境要求请参见[搭建轻量版编译环境](https://docs.opengauss.org/zh/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html)。以下命令需要已通过 configure/Make 完成编译的 openGauss 轻量版源码树。

将 [Plugin 仓](https://atomgit.com/opengauss/Plugin)中的 `contrib/supabase_vault` 放入该源码树的 `contrib` 目录，在 openGauss 源码根目录下单独编译安装：

```bash
make -C contrib/supabase_vault all install SODIUM_ROOT=/path/to/libsodium-install
```

### 准备根密钥

由数据库操作系统账号在私有目录中生成一次 32 字节随机密钥，以 64 个十六进制字符保存。以下命令中的目录必须为首次创建，不能覆盖已有密钥：

```bash
(set -eu
umask 077
mkdir /path/to/vault-key
openssl rand -hex 32 > /path/to/vault-key/root.key
cat > /path/to/vault-key/getkey.sh <<'EOF'
#!/bin/sh
exec cat /path/to/vault-key/root.key
EOF
chmod 700 /path/to/vault-key/getkey.sh
)
```

getkey.sh 需成功退出，并向标准输出写出恰好 64 个十六进制字符，可带一个末尾换行。仅允许数据库操作系统账号访问该目录与密钥。

### 配置和创建扩展

需要管理员手动将 `supabase_vault` 加入 `postgresql.conf` 的 `shared_preload_libraries` 列表，并配置根密钥程序。保留已有库名，以下仅展示本插件的配置项：

```conf
shared_preload_libraries = 'supabase_vault'
vault.getkey_script = '/path/to/vault-key/getkey.sh'
```

重启实例。

在目标数据库执行以下语句：

```sql
CREATE EXTENSION supabase_vault;
```

## GUC 参数

### vault.getkey_script

**参数说明**：指定获取根密钥的程序。实例启动时，插件检查程序的执行权限、退出状态和输出，读取 32 字节的根密钥。

该参数属于POSTMASTER类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：字符串，数据库服务账号可执行的程序路径。程序必须成功退出，并向标准输出写出 64 个十六进制字符，末尾可带一个换行符。

**默认值**：数据库共享文件目录下的 `extension/pgsodium_getkey`。

## 接口参考

| 接口 | 说明 |
|---|---|
| vault.create_secret(new_secret text, new_name text DEFAULT NULL, new_description text DEFAULT '', new_key_id uuid DEFAULT NULL) | 加密保存秘密，返回 uuid |
| vault.update_secret(secret_id uuid, new_secret text DEFAULT NULL, new_name text DEFAULT NULL, new_description text DEFAULT NULL, new_key_id uuid DEFAULT NULL) | 更新指定秘密；未给定属性保持 |
| vault.secrets | 保存 id、name、description、secret 密文、nonce、key_id 及时间等元数据 |
| vault.decrypted_secrets | 在查询时解密，额外提供 decrypted_secret |
| vault._crypto_aead_det_encrypt(bytea, bytea, bigint, bytea, bytea) | 底层认证加密，参数为消息、附加认证数据、key_id、context、nonce |
| vault._crypto_aead_det_decrypt(bytea, bytea, bigint, bytea, bytea) | 底层认证解密；密文或认证数据不匹配时拒绝 |
| vault._crypto_aead_det_noncegen() | 生成随机 nonce |

### 权限

函数默认撤销 PUBLIC 执行权。写入角色需 schema 使用权和对应创建、更新函数执行权；读取解密视图还需底层解密执行权。例如，为已有 reader 角色授予读取权限：

```sql
GRANT USAGE ON SCHEMA vault TO reader;
GRANT SELECT ON vault.decrypted_secrets TO reader;
GRANT EXECUTE ON FUNCTION vault._crypto_aead_det_decrypt(
    bytea, bytea, bigint, bytea, bytea) TO reader;
```

## 使用示例

### 创建、读取和更新秘密

以下示例使用演示秘密，在已完成根密钥和预加载配置的数据库中执行：

```sql
SELECT vault.create_secret('example-api-key', 'api_key', 'example');
SELECT id, name, secret FROM vault.secrets;
SELECT name, decrypted_secret FROM vault.decrypted_secrets;
SELECT vault.update_secret(
    (SELECT id FROM vault.secrets WHERE name = 'api_key'),
    new_secret := 'updated-example-key',
    new_name := 'api_key_v2', new_description := 'updated example');
SELECT name, description, decrypted_secret
FROM vault.decrypted_secrets WHERE name = 'api_key_v2';
```

secret 为密文，decrypted_secret 为解密后的文本；未传入的更新属性保持原值。

### 生成 nonce

```sql
SELECT octet_length(vault._crypto_aead_det_noncegen()) AS nonce_bytes;
```

### 底层认证加密和解密

以下在同一个 gsql 连接中执行，通过临时表保存同一组 nonce、附加认证数据和密文：

```sql
CREATE TEMP TABLE vault_crypto_example (
    nonce bytea, additional bytea, ciphertext bytea
) WITH (storage_type=astore);
INSERT INTO vault_crypto_example(nonce, additional)
VALUES (vault._crypto_aead_det_noncegen(), convert_to('example-record', 'UTF8'));
UPDATE vault_crypto_example SET ciphertext = vault._crypto_aead_det_encrypt(
    convert_to('example plaintext', 'UTF8'), additional, 0,
    convert_to('pgsodium', 'UTF8'), nonce);
SELECT encode(ciphertext, 'hex') FROM vault_crypto_example;
SELECT convert_from(vault._crypto_aead_det_decrypt(
    ciphertext, additional, 0, convert_to('pgsodium', 'UTF8'), nonce), 'UTF8')
FROM vault_crypto_example;
-- example plaintext
DROP TABLE vault_crypto_example;
```

解密须使用与加密一致的附加认证数据、context 和 nonce。日常秘密管理可直接使用 create_secret、update_secret 和解密视图。

### 备份与恢复

数据库备份需包含扩展配置数据，并单独保护外部根密钥；恢复端需同版插件和相同根密钥。使用 gs_dump 时应包含扩展：

```bash
gs_dump -h 127.0.0.1 -p 5432 -U dbadmin \
  --include-extensions -F c -f exampledb.dump exampledb
```

连接信息和输出文件按实际环境替换。外部根密钥需另行受控备份。

## 删除扩展

```sql
DROP EXTENSION supabase_vault;
```
