// tests/test_kv_rpc_e2e.cc
// KV × RPC 端到端冒烟测试。
//
// 进程内起真实服务:KVDB + KVService + RpcServer,EventLoop 跑在后台线程
// (模式对齐 rpc_framework tests/test_integration.cc);
// 客户端用 RpcSyncClient 走完整协议栈(18B 固定头 + protobuf + CRC32)。
//
// 重要:3 个 TODO(kv_service.cc)没填完之前,本测试必然挂在 CASE 1——
// 这是预期的失败模式,提醒你回 kv_service.cc 填 TODO,不是测试本身有问题。
//
// 必须用 Debug 构建跑(Release 的 -DNDEBUG 会把 assert 全部禁掉,测试变假绿)。

#include <arpa/inet.h>
#include <netinet/in.h>
#include <unistd.h>

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "client/rpc_sync_client.h"
#include "network/event_loop.h"
#include "server/rpc_server.h"
#include "kv_db.h"
#include "kv_service.h"
#include "kv_service.pb.h"

using namespace rpc;

namespace {

const uint16_t kTestPort = 19099;  // 避开 echo 8888 / docker 9000

// —— RPC 调用助手:组内层 proto → 同步调用 → 解析内层响应 ——
// 框架层(resp.success)必须成功,业务结果看返回的 status。

kvrpc::StatusCode rpcPut(RpcSyncClient& client, const std::string& k, const std::string& v) {
    kvrpc::PutRequest inner;
    inner.set_key(k);
    inner.set_value(v);
    RpcRequest req;
    req.set_payload(inner.SerializeAsString());

    RpcResponse resp = client.call("KVService", "Put", req, 5000);
    assert(resp.success());
    kvrpc::PutResponse r;
    assert(r.ParseFromString(resp.payload()));
    return r.status();
}

kvrpc::StatusCode rpcGet(RpcSyncClient& client, const std::string& k, std::string* value) {
    kvrpc::GetRequest inner;
    inner.set_key(k);
    RpcRequest req;
    req.set_payload(inner.SerializeAsString());

    RpcResponse resp = client.call("KVService", "Get", req, 5000);
    assert(resp.success());
    kvrpc::GetResponse r;
    assert(r.ParseFromString(resp.payload()));
    if (r.status() == kvrpc::OK) *value = r.value();
    return r.status();
}

kvrpc::StatusCode rpcDelete(RpcSyncClient& client, const std::string& k) {
    kvrpc::DeleteRequest inner;
    inner.set_key(k);
    RpcRequest req;
    req.set_payload(inner.SerializeAsString());

    RpcResponse resp = client.call("KVService", "Delete", req, 5000);
    assert(resp.success());
    kvrpc::DeleteResponse r;
    assert(r.ParseFromString(resp.payload()));
    return r.status();
}

} // namespace

int main() {
    // 0. 独立临时 DB 目录(按 pid 区分,跑前跑后清理)
    const std::string dbdir = "/tmp/kv_rpc_e2e_" + std::to_string(static_cast<long long>(::getpid()));
    std::system(("rm -rf " + dbdir).c_str());

    // 1. 打开引擎(进程级 owner,比 server 和 service 活得久)
    kv::KVDB::Options options;
    options.dbname = dbdir;
    std::unique_ptr<kv::KVDB> db;
    kv::Status s = kv::KVDB::Open(options, &db);
    assert(s.ok());

    // 2. 后台线程跑 RPC server(写法对齐 test_integration.cc 的 startServer)
    std::atomic<bool> quit{false};
    std::thread serverThread([&]() {
        EventLoop loop;
        struct sockaddr_in addr;
        std::memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_port = htons(kTestPort);
        addr.sin_addr.s_addr = INADDR_ANY;

        RpcServer server(&loop, addr);
        server.registerService(std::make_shared<KVService>(db.get()));
        server.start();
        loop.runEvery(0.05, [&]() { if (quit.load()) loop.quit(); });
        loop.loop();
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(300));  // 等 listen 起来

    // 3. 客户端连接
    RpcSyncClient client("127.0.0.1", kTestPort);
    assert(client.connect());

    std::string value;

    // CASE 1:Get 不存在的 key → 框架层成功 + 业务层 NOT_FOUND
    assert(rpcGet(client, "no_such_key", &value) == kvrpc::NOT_FOUND);
    std::cout << "[1] get missing key -> NOT_FOUND  OK" << std::endl;

    // CASE 2:Put → OK
    assert(rpcPut(client, "name", "machao") == kvrpc::OK);
    std::cout << "[2] put name=machao  OK" << std::endl;

    // CASE 3:Get 读回 → 读写一致
    assert(rpcGet(client, "name", &value) == kvrpc::OK);
    assert(value == "machao");
    std::cout << "[3] get name -> \"machao\"  OK" << std::endl;

    // CASE 4:覆盖写 → 读到新值
    assert(rpcPut(client, "name", "xiaofei") == kvrpc::OK);
    assert(rpcGet(client, "name", &value) == kvrpc::OK);
    assert(value == "xiaofei");
    std::cout << "[4] overwrite -> new value  OK" << std::endl;

    // CASE 5:Delete → OK;再 Get → NOT_FOUND(tombstone 语义)
    assert(rpcDelete(client, "name") == kvrpc::OK);
    assert(rpcGet(client, "name", &value) == kvrpc::NOT_FOUND);
    std::cout << "[5] delete -> get NOT_FOUND  OK" << std::endl;

    // CASE 6:100 个 key 批量写读全一致
    for (int i = 0; i < 100; ++i) {
        assert(rpcPut(client, "key" + std::to_string(i), "val" + std::to_string(i)) == kvrpc::OK);
    }
    for (int i = 0; i < 100; ++i) {
        assert(rpcGet(client, "key" + std::to_string(i), &value) == kvrpc::OK);
        assert(value == "val" + std::to_string(i));
    }
    std::cout << "[6] 100 keys write/read consistent  OK" << std::endl;

    // CASE 7:100KB 大 value 往返 —— 压 codec 的 body_len / CRC32 路径(上限 10MB)
    std::string big(100 * 1024, 'x');
    for (size_t i = 0; i < big.size(); i += 7) big[i] = static_cast<char>('A' + (i % 26));
    assert(rpcPut(client, "bigkey", big) == kvrpc::OK);
    assert(rpcGet(client, "bigkey", &value) == kvrpc::OK);
    assert(value == big);
    std::cout << "[7] 100KB value roundtrip  OK" << std::endl;

    // CASE 8:4 个客户端并发写读。
    // 服务层无状态 + KVDB 内置并发控制 → 不需要任何额外加锁。
    {
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([t]() {
                RpcSyncClient c("127.0.0.1", kTestPort);
                assert(c.connect());
                for (int i = 0; i < 50; ++i) {
                    std::string k = "t" + std::to_string(t) + "_k" + std::to_string(i);
                    std::string v = "t" + std::to_string(t) + "_v" + std::to_string(i);
                    assert(rpcPut(c, k, v) == kvrpc::OK);
                }
                std::string got;
                for (int i = 0; i < 50; ++i) {
                    std::string k = "t" + std::to_string(t) + "_k" + std::to_string(i);
                    assert(rpcGet(c, k, &got) == kvrpc::OK);
                    assert(got == "t" + std::to_string(t) + "_v" + std::to_string(i));
                }
            });
        }
        for (auto& th : threads) th.join();
    }
    std::cout << "[8] 4 clients x 50 keys concurrent  OK" << std::endl;

    // 4. 收尾:停 server → join → 关引擎(后台 flush/compaction 线程优雅退出)→ 清目录
    quit.store(true);
    serverThread.join();
    db.reset();
    std::system(("rm -rf " + dbdir).c_str());

    std::cout << "\nAll kv rpc e2e tests passed." << std::endl;
    return 0;
}
