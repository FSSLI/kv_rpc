// src/kv_service.h
#ifndef KV_SERVICE_H
#define KV_SERVICE_H

#include <string>
#include "server/rpc_service.h"

// 前向声明:头文件不引入 KV 引擎头文件。
// 好处:引擎内部头文件(k memtable/sstable 等)变化不触发服务层重编译,
// 也避免 KV 头文件链(memtable.h → skiplist ...)传染到 RPC 侧。
namespace kv { class KVDB; }

namespace rpc {

// KVService:把 LSM-Tree KV 引擎挂到 RPC 框架后面。
// 线上服务名 "KVService",方法名 "Get" / "Put" / "Delete"。
//
// 线程模型:RpcServer 在 EventLoop 线程上分发请求(框架当前单线程处理),
// 但即使未来框架引入多线程分发也不需要改这里——
// KVDB 内部自带 mutex_ 做并发控制(Week 3 双 MemTable / 后台线程那套),
// 本服务层完全无状态(除 db_ 指针外没有成员变量),天然并发安全。
class KVService : public RpcService {
public:
    // db 为非拥有指针:生命周期由进程级 owner(kv_server_main / 测试 main)保证,
    // 它先于 service 构造、后于 service 析构。服务只借用,不管理。
    explicit KVService(kv::KVDB* db);

    std::string serviceName() const override { return "KVService"; }

private:
    void get(const RpcRequest& request, RpcResponse* response);
    void put(const RpcRequest& request, RpcResponse* response);
    void del(const RpcRequest& request, RpcResponse* response);  // delete 是 C++ 关键字,方法名用 del

    kv::KVDB* db_;  // 非拥有
};

} // namespace rpc

#endif
