# address_standardizer

## 概述

address_standardizer 将地址解析为结构化字段，并根据词典、地名表和规则表进行标准化，扩展版本为 3.3.7。它可与 address_standardizer_data_us 配合使用，也可使用自行维护的规则，不依赖 PostGIS。

## 限制

- 无需手动配置 `shared_preload_libraries`。
- 不提供地理编码，不返回经纬度，也不验证地址真实存在。
- 随附美国词典和规则不包含中国省市区街道模型，本次不提供中国地址标准化能力。
- 调用者需有函数、schema 使用权限及词典、地名、规则表的 SELECT 权限。
- A 模式使用前需保留空字符串语义，在 behavior_compat_options 中加入 accept_empty_str，并保留已有其他选项。
- 默认不支持删除本扩展。将 `support_extended_features` 设为 `on` 并重启实例后，若没有其他对象依赖本扩展，即可执行 `DROP EXTENSION`。

## 安装

在 openEuler 上编译 `address_standardizer` 前，请以 root 用户执行以下命令，安装 PCRE2 8 位库的开发文件。

```bash
yum install -y pcre2-devel
```

运行 `address_standardizer` 的服务器需要 `pcre2` 软件包提供的运行库 `libpcre2-8.so.0`。

编译环境要求请参见[搭建轻量版编译环境](https://docs.opengauss.org/zh/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html)。以下命令需要已通过 configure/Make 完成编译的 openGauss 轻量版源码树。

将 [Plugin 仓](https://atomgit.com/opengauss/Plugin)中的 `contrib/address_standardizer` 放入该源码树的 `contrib` 目录，在 openGauss 源码根目录下单独编译安装：

```bash
make -C contrib/address_standardizer all install
```

上述命令同时安装主扩展和美国规则数据扩展的文件，使用时分别创建所需扩展。美国规则数据见 [address_standardizer_data_us](address_standardizer_data_us.md)。

在目标数据库执行以下语句：

```sql
CREATE EXTENSION address_standardizer;
```

## 接口参考

### 地址解析

```sql
parse_address(address text)
```

返回 num、street、street2、address1、city、state、zip、zipplus、country 字段。它用于解析整串地址，不根据用户的标准化词典改写结果。

### 地址标准化

```sql
standardize_address(lextab text, gaztab text, rultab text, address text)
standardize_address(lextab text, gaztab text, rultab text, micro text, macro text)
```

| 参数 | 说明 |
|---|---|
| lextab | 一般词汇及缩写词典表名，可指定 schema.table |
| gaztab | 地名词典表名 |
| rultab | 标准化规则表名 |
| address | 完整地址 |
| micro | 门牌、街道等局部地址 |
| macro | 城市、州、邮编等区域地址 |

两个重载均返回 stdaddr。其 16 个字段为 building、house_num、predir、qual、pretype、name、suftype、sufdir、ruralroute、extra、city、state、country、postcode、box、unit；不存在的地址成分可为空。

规则通过数据库表读取，支持缓存和自定义词典。无法识别的地址不应被视为已经通过真实性校验。

## 使用示例

### 解析完整地址

```sql
SELECT * FROM parse_address('123 Main Street, Kansas City, MO 45678');
```

查看 num、street、city、state、zip 等拆分字段。

### 标准化完整地址

先创建配套的[美国数据扩展](address_standardizer_data_us.md)：

```sql
CREATE EXTENSION address_standardizer_data_us;
SELECT * FROM standardize_address('us_lex', 'us_gaz', 'us_rules',
    '123 Main Street, Kansas City, MO 45678');
```

### 分别传入局部地址与区域地址

```sql
SELECT house_num, name, suftype, city, state, postcode
FROM standardize_address('us_lex', 'us_gaz', 'us_rules',
    '123 Main Street', 'Kansas City, MO 45678');
-- 123 | MAIN | STREET | KANSAS CITY | MISSOURI | 45678
```

### 使用自定义词典

复制词典和规则到独立表，添加演示缩写后调用同一接口：

```sql
CREATE TABLE address_example_lex AS SELECT * FROM us_lex;
CREATE TABLE address_example_gaz AS SELECT * FROM us_gaz;
CREATE TABLE address_example_rules AS SELECT * FROM us_rules;
INSERT INTO address_example_lex(seq, word, stdword, token, is_custom)
SELECT 1, 'EXAMPLERD', 'ROAD', token, true
FROM us_lex WHERE word = 'RD' ORDER BY seq LIMIT 1;
SELECT * FROM standardize_address('address_example_lex', 'address_example_gaz',
    'address_example_rules', '123 Main EXAMPLERD', 'Kansas City, MO 45678');
DROP TABLE address_example_lex, address_example_gaz, address_example_rules;
```

数据安装在自定义 schema 时，将表名写为 schema.table，例如 address_data.us_lex。

## 删除扩展

```sql
DROP EXTENSION address_standardizer;
```
