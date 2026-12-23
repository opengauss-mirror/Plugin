# address_standardizer_data_us

## 概述

address_standardizer_data_us 为地址标准化提供美国词典、地名和规则数据，扩展版本为 3.3.7。它不增加函数，通常与 [address_standardizer](address_standardizer.md) 配合使用。

## 限制

- 无需手动配置 `shared_preload_libraries`。
- 仅提供美国地址规则，不提供中国地址词典和标准化能力。
- 可在创建时选择 schema；安装后不支持整体 ALTER EXTENSION SET SCHEMA，原因是当前内核的序列迁移限制。
- 卸载会删除词典表及其中的用户自定义行，应先备份。
- A 模式创建和使用前需保留空字符串语义，在 behavior_compat_options 中加入 accept_empty_str，并保留已有其他选项。
- 默认不支持删除本扩展。将 `support_extended_features` 设为 `on` 并重启实例后，若没有其他对象依赖本扩展，即可执行 `DROP EXTENSION`。

## 安装

本扩展为 SQL 数据包，与 [address_standardizer](address_standardizer.md) 共用源码目录。若已编译并安装该目录中的扩展文件，可直接执行下方的 `CREATE EXTENSION` 语句。

在 openEuler 上编译 `address_standardizer` 前，请以 root 用户执行以下命令，安装 PCRE2 8 位库的开发文件。

```bash
yum install -y pcre2-devel
```

编译环境要求请参见[搭建轻量版编译环境](https://docs.opengauss.org/zh/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html)。以下命令需要已通过 configure/Make 完成编译的 openGauss 轻量版源码树。

将 [Plugin 仓](https://atomgit.com/opengauss/Plugin)中的 `contrib/address_standardizer` 放入该源码树的 `contrib` 目录，在 openGauss 源码根目录下单独编译安装：

```bash
make -C contrib/address_standardizer all install
```

上述命令会同时安装两个扩展的文件，使用时分别创建所需扩展。

在目标数据库执行以下语句：

```sql
CREATE EXTENSION address_standardizer_data_us;
```

control 未强制声明对主插件的依赖，数据扩展可独立存在；需要执行标准化时另行创建 address_standardizer。

## 数据对象

| 对象 | 说明 |
|---|---|
| us_lex | 词汇、缩写、标准形式及 token 分类 |
| us_gaz | 地名、标准形式及 token 分类 |
| us_rules | token 序列到地址字段的规则与优先级 |
| 配套序列 | 分配数据行标识 |
| is_custom | 区分内置与自定义行；内置行标记 false，自定义行默认 true |

可直接查询和按既有结构扩充词典。执行标准化的角色需有对应表 SELECT 权限；修改规则另需相应写权限。扩展配置导出只包含自定义行，恢复时内置行由扩展安装 SQL 提供，避免重复导入。

## 使用示例

### 查询三类数据

```sql
SELECT seq, word, stdword, token, is_custom FROM us_lex ORDER BY id LIMIT 5;
SELECT seq, word, stdword, token, is_custom FROM us_gaz ORDER BY id LIMIT 5;
SELECT rule, is_custom FROM us_rules ORDER BY id LIMIT 5;
```

### 添加和删除自定义词汇

```sql
INSERT INTO us_lex(seq, word, stdword, token)
SELECT 1, 'EXAMPLERD', 'ROAD', token
FROM us_lex WHERE word = 'RD' ORDER BY seq LIMIT 1;
SELECT word, stdword, is_custom FROM us_lex WHERE word = 'EXAMPLERD';
DELETE FROM us_lex WHERE word = 'EXAMPLERD' AND is_custom;
```

省略 id 时由配套序列分配；省略 is_custom 时默认为 true。自定义地名和规则也使用同样的 is_custom 标记。

### 自定义地名与规则模板

```sql
BEGIN;
INSERT INTO us_gaz(seq, word, stdword, token)
SELECT 1, 'EXAMPLETOWN', 'EXAMPLE CITY', token FROM us_gaz ORDER BY id LIMIT 1;
INSERT INTO us_rules(rule) SELECT rule FROM us_rules ORDER BY id LIMIT 1;
SELECT word, stdword, is_custom FROM us_gaz WHERE word = 'EXAMPLETOWN';
SELECT rule, is_custom FROM us_rules WHERE is_custom;
ROLLBACK;
```

此处复制已有规则作为编辑模板，事务回滚后不保留演示修改。实际规则需按 token 序列和优先级维护。

### 配合主插件执行标准化

```sql
CREATE EXTENSION address_standardizer;
SELECT house_num, name, city, state
FROM standardize_address('us_lex', 'us_gaz', 'us_rules',
    '123 Main Street', 'Kansas City, MO 45678');
```

### 选择安装 schema

以下在尚未创建本数据扩展的数据库中执行，作为默认 schema 安装方式的替代：

```sql
CREATE SCHEMA address_data;
CREATE EXTENSION address_standardizer_data_us WITH SCHEMA address_data;
SELECT * FROM standardize_address('address_data.us_lex', 'address_data.us_gaz',
    'address_data.us_rules', '123 Main Street', 'Kansas City, MO 45678');
```

### 导出自定义数据

```bash
gs_dump -h 127.0.0.1 -p 5432 -U dbadmin \
  --include-extensions -F c -f address-example.dump exampledb
```

连接信息按实际环境替换。内置数据由扩展安装脚本提供，配置导出只包含 is_custom=true 的自定义行。

## 删除扩展

```sql
DROP EXTENSION address_standardizer_data_us;
```
