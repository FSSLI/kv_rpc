# kv_rpc

> 两个自研轮子拼成一个服务:自研 LSM-Tree KV 存储引擎 + 自研 RPC 框架,联动的远程 KV 服务。

[[e2e](https://img.shields.io/badge/e2e-8%2F8%20passing-brightgreen)]() [[build](https://img.shields.io/badge/build-Debug%20required-yellow)]() [[submodules](https://img.shields.io/badge/submodules-2-blue)]()

仓库以 git submodule 引用两个上游工程,**不复制**任何源码:

| Submodule | 仓库 | 作用 |
|-----------|------|------|
| `third_party/rpc_framework` | [FSSLI/rpc_framework](https://github.com/FSSLI/rpc_framework) | 18B 自定义协议头 + protobuf + CRC32 + EventLoop,单核 48,765 QPS、p99 382μs(echo 压测) |
| `third_party/kv_engine`     | [FSSLI/kv_engine](https://github.com/FSSLI/kv_engine)     | LSM-Tree,BlockCache / 双 MemTable 异步刷盘 / 自动 Compaction / 布隆过滤器 |

## 架构

```
        kv_client / 任意客户端                       kv_server
   ┌──────────────────────┐   TCP 18B 头        ┌──────────────────────────┐
   │ RpcSyncClient         │  + protobuf body  │ RpcServer(EventLoop 单线程)│
   │   call("KVService",   │  + CRC32          │   │ 按 service+method 分发   │
   │        "Get", req)   │ ─────────────────► │   ▼                       │
   └──────────────────────┘                    │ KVService(本仓库,无状态)  │
      外层 RpcRequest/Response                 │   │ db_->Get/Put/Delete    │
      内层 kvrpc.GetRequest/...                │   ▼                       │
      (双层 proto)                             │ KVDB(LSM 引擎,自带并发)   │
                                               └──────────────────────────┘
```

**双层错误模型**——这是这个项目最值得讲的设计点:

- **框架层** `RpcResponse.success` / `error_msg`:传输、分发、parse 的成败。
- **业务层** 内层 `kvrpc::StatusCode`:`OK / NOT_FOUND / CORRUPTION / NOT_SUPPORTED / INVALID_ARGUMENT / IO_ERROR`,与引擎 `kv::StatusCode` 一一对应。
- 两层正交:`Get` 一个不存在的 key,`success=true` + `status=NOT_FOUND`——`NOT_FOUND` 是**业务语义**,不是 RPC 失败。

> 面试官追问「NotFound 算不算 RPC 失败」时,这就是答案:框架只管"我有没有把请求送过去、把响应解出来",业务层单独负责"操作在业务上成不成功"。

## 端到端测试(8 CASE)

`tests/test_kv_rpc_e2e.cc`——进程内起真实 `KVDB + RpcServer`,客户端走完整协议栈(18B 头 + protobuf + CRC32):

| # | 用例 | 考什么 |
|---|------|--------|
| 1 | `get` 不存在的 key | 双层错误模型:框架成功 + 业务 NOT_FOUND |
| 2 | `put name=machao` | 业务 OK |
| 3 | `get name` 读回 | 读写一致 |
| 4 | 覆盖写读到新值 | 覆盖写幂等 → 客户端可重试 |
| 5 | `delete` 后 `get` 拿到 NOT_FOUND | LSM tombstone 语义:Delete 在 LSM 是写 tombstone,不存在性只在 Get 暴露 |
| 6 | 100 个 key 批量写读一致 | 批处理正确性 |
| 7 | 100KB 大 value 往返 | codec `body_len` / CRC32 路径(codec 上限 10MB) |
| 8 | 4 客户端 × 50 key 并发 | 服务层无状态 + KVDB 内置并发控制,不需要额外加锁 |

跑(注意:**必须 Debug 构建**,Release 的 `-DNDEBUG` 会把 `assert` 全禁掉,测试变假绿):

```bash
mkdir build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Debug
make -j$(nproc) && ctest --output-on-failure
# 8/8 通过
```

## 网络压测

`bench/bench_kv_client.cc`——纯客户端工具,只走 RPC 链路 + 内层 proto,**不依赖引擎代码**,测的是「网络 + 序列化 + 引擎」端到端延迟。和引擎本地 `bench_kv` 对比,网络 + 序列化开销占比一目了然。

### 跑法

```bash
# 终端 1:启服务
./kv_server /tmp/bench_db 9001

# 终端 2:压测(默认 8 线程 / 10 秒 / 1 万 key / 128B value / 90% 读)
./bench_kv_client 127.0.0.1 9001

# 或自定参数
./bench_kv_client <host> <port> [threads] [duration_sec] [keys] [value_size] [read_percent]
```

### 输出

```
=== kv_rpc benchmark ===
server 127.0.0.1:9001 | threads 8 | duration 10s | keys 10000 | value 128B | read:write = 90:10
[run] 10.00s
  Get  :    30395 ops |     3039 ops/s | avg   2156 us | p50   1856 us | p99   7861 us | p999  11161 us | err 0
  Put  :     3486 ops |      348 ops/s | avg   4132 us | p50   3780 us | p99  10152 us | p999  15241 us | err 0
[overall] 33881 ops | 3387 ops/s | errors 0 (0.00%)
[summary] get_qps=3039 get_p50=1856us get_p99=7861us put_qps=348 put_p50=3780us put_p99=10152us total_qps=3387
```

### 数字

| 来源 | 场景 | 工具 | 线程 | Get QPS | Get p50 | Get p99 | Put QPS | Put p50 | Put p99 |
|------|------|------|------|---------|---------|---------|---------|---------|---------|
| 引擎本地 | 1 万 key, 128B, sync=1, 读写分开测 | `bench_kv` | 1 | 1,129,720 | 0.58us | 10.4us | 533 | 1495us | 5254us |
| RPC 远程(loopback) | 1 万 key, 128B, 90% 读 | `bench_kv_client` | 8 | 3,039 | 1856us | 7861us | 348 | 3780us | 10152us |

> **口径说明**:
> - 两行数据**不同口径、不能直接比快慢**:引擎本地是**单线程、读写分开**(`fillrandom` / `readrandom`),RPC 远程是 **8 线程、90% 读混合**;引擎本地是全新 DB(纯 memtable 命中),RPC 远程跑完 load 阶段已触发 flush 落盘,读走 memtable + L0 SST + BlockCache 混合路径。
> - **Put**:两行都 ~350-530 QPS、p99 毫秒级——瓶颈一致指向 **WAL 每次写 fsync**(`sync=1`),网络层对 Put 几乎不增加开销,引擎的 fsync-bound 特性贯穿到远程调用。
> - **Get**:引擎本地 p50 0.58us(纯 memtable 微秒级),RPC 远程 p50 1856us——**网络 + 协议编解码 + protobuf 序列化占了约 99.9% 的延迟**,这正是「量化网络开销」想看到的结论:单机引擎足够快,远程服务的吞吐天花板在网络栈,不在存储引擎。

> 1 行 WSL 复现:`./bench_kv_client 127.0.0.1 9001 8 10 10000 128 90`,把 `[summary]` 那一行贴过来。

## 快速开始

### 1. 克隆(含 submodule)

```bash
git clone --recursive https://github.com/FSSLI/kv_rpc.git
cd kv_rpc
# 已经 --recursive 了;若忘记:
# git submodule update --init --recursive
```

### 2. 装依赖(WSL Ubuntu 22.04)

```bash
sudo apt install -y protobuf-compiler libprotobuf-dev
```

> 与 `rpc_framework` 仓库里 `rpc_service.pb.cc` 同版本(protoc 3.12.4)对齐——直接 `apt install` 即可。

### 3. 编译

```bash
mkdir build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Debug   # 测试必须 Debug,Release 的 -DNDEBUG 禁 assert 会假绿
make -j$(nproc)
```

产物:`kv_server`、`kv_client`、`bench_kv_client`、`test_kv_rpc_e2e`。
`kv_service.pb.{h,cc}` 构建时由本机 protoc 现场生成——不提交生成物,杜绝版本漂移。

### 4. 跑起来

```bash
# 一个终端:起服务
./kv_server /tmp/kv_demo 9001

# 另一个终端:冒烟
./kv_client 127.0.0.1 9001 put hello world   # status=OK
./kv_client 127.0.0.1 9001 get hello         # status=OK value="world"
./kv_client 127.0.0.1 9001 delete hello      # status=OK
./kv_client 127.0.0.1 9001 get hello         # status=NOT_FOUND

# 压测
./bench_kv_client 127.0.0.1 9001
```

> 框架默认打调试日志(enableReading/handleEvent 刷屏)。压测/演示时:`cmake .. -DRPC_SILENT=ON` 重新构建静默(框架自带开关,见 `rpc_framework/CMakeLists.txt`)。

## 仓库结构

```
kv_rpc/
├── proto/kv_service.proto         # Get/Put/Delete 接口(独立 package kvrpc)
├── src/kv_service.{h,cc}          # KVService(RpcService 子类,头文件前向声明 KVDB)
├── kv_server_main.cc              # 进程入口:打开 KVDB → 注册 KVService → 起 RPC server
├── client/kv_client_cli.cc        # CLI 冒烟工具
├── bench/bench_kv_client.cc       # 多线程网络压测
├── tests/test_kv_rpc_e2e.cc       # 8 CASE 端到端
├── CMakeLists.txt                 # 引用两个 submodule,不复制源码
├── .gitmodules                    # submodule 声明(rpc_framework / kv_engine)
├── .gitignore
├── scripts/init_repo.sh           # git init + submodule add + 首次 commit
└── README.md                      # 本文件
```

## 面试话术

> 基于自研 RPC 框架(18B 自定义协议头 + protobuf 序列化 + CRC32 校验,单核 echo 压测 48,765 QPS、p99 382μs)与自研 LSM-Tree KV 存储引擎(BlockCache / 双 MemTable 异步刷盘 / 自动 Compaction / 布隆过滤器),设计并实现远程 KV 服务:
> - 定义 Get/Put/Delete protobuf 接口,设计**传输层 × 业务层双层错误模型**(框架 `success` 与业务 `status` 正交,NotFound 归业务语义);
> - 服务层无状态,依托引擎内置并发控制(互斥锁 + 双条件变量)支撑多客户端并发读写,4 客户端并发 e2e 全绿;
> - 端到端冒烟覆盖批量读写、覆盖写、tombstone 删除、100KB 大 value 与并发场景;
> - 网络压测 Get/Put 分开统计 QPS 与 p50/p99,对比引擎本地数字量化网络 + 序列化开销占比(本地 Get p50 0.58us vs 远程 1856us,网络栈占 99.9% 延迟)。

## 面试考点(自检)

1. **为什么不用 gRPC 自己造轮子?**——学习项目:自己实现协议头(粘包处理)、编解码、连接管理、服务分发,每个决策亲手做过;gRPC 是黑盒。代价:生态、HTTP/2 流控等没有。
2. **NotFound 为什么不是 RPC 失败?**——双层错误模型,见上。
3. **Delete 不存在的 key 为什么返回 OK?**——LSM tombstone,存在性只在 Get 暴露,真正清理由 Compaction 完成。
4. **服务层需要加锁吗?**——不需要:无状态薄层 + KVDB 内部自带锁,这是「存储引擎线程安全」设计的红利。
5. **单机到分布式还差什么?**——框架已有 `MemoryRegistry` + `ConsistentHash`,按 key 哈希分片到多节点即可演进。
6. **大 value 边界?**——codec `body_len` 上限 10MB(`kMaxBodyLen`,防 DoS),e2e 用 100KB 验证过。
7. **服务层为什么头文件前向声明 KVDB?**——引擎内部头文件链(memtable → skiplist ...)不传染到 RPC 侧,引擎内部改动不触发服务层重编译。

## 简历 8.1 就绪线

- ✅ RPC 框架(单核 48,765 QPS / p99 382μs,18B 自定义协议头 + protobuf + CRC32)
- ✅ KV 引擎(LSM-Tree / BlockCache / 异步 flush / 自动 Compaction / 布隆过滤器)
- ✅ 远程 KV 服务(本仓库,e2e 8/8,双层错误模型,网络压测)
- ⏳ 博客复盘:发 blog.myxingchen.xyz("两个自研轮子如何拼成一个服务")

## 部署

`kv.myxingchen.xyz` 上的 live demo 由 systemd + nginx + HTTP→RPC 代理组成,见 `deploy/` 目录(部署脚本 + 代理 + systemd unit + nginx server 块)。

## 致谢

`kv_engine` 内部细节(跳表 / WAL / Compaction / BlockCache / 布隆过滤器)见 [FSSLI/kv_engine](https://github.com/FSSLI/kv_engine) 仓库与 `blog.myxingchen.xyz` 的系列博客。RPC 框架细节见 [FSSLI/rpc_framework](https://github.com/FSSLI/rpc_framework)。
