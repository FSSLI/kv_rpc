// client/kv_client_cli.cc
// KV 服务命令行冒烟工具。调用方式对齐 rpc_framework examples/rpc/rpc_sync_test.cc:
// 内层请求 proto 序列化后塞进 RpcRequest.payload,响应从 RpcResponse.payload 解析。
//
// 用法:
//   kv_client <host> <port> get    <key>
//   kv_client <host> <port> put    <key> <value>
//   kv_client <host> <port> delete <key>
//
// 退出码:0 = 业务 OK;1 = 连接失败 / RPC 失败 / 业务非 OK;2 = 用法错误。

#include <cstdlib>
#include <iostream>
#include <string>

#include "client/rpc_sync_client.h"
#include "kv_service.pb.h"

using namespace rpc;

namespace {

void usage(const char* prog) {
    std::cerr << "usage:\n"
              << "  " << prog << " <host> <port> get <key>\n"
              << "  " << prog << " <host> <port> put <key> <value>\n"
              << "  " << prog << " <host> <port> delete <key>\n";
}

const char* statusName(kvrpc::StatusCode st) {
    switch (st) {
        case kvrpc::OK:               return "OK";
        case kvrpc::NOT_FOUND:        return "NOT_FOUND";
        case kvrpc::CORRUPTION:       return "CORRUPTION";
        case kvrpc::NOT_SUPPORTED:    return "NOT_SUPPORTED";
        case kvrpc::INVALID_ARGUMENT: return "INVALID_ARGUMENT";
        case kvrpc::IO_ERROR:         return "IO_ERROR";
        default:                      return "UNKNOWN";
    }
}

// 打印业务结果并给出退出码
int report(kvrpc::StatusCode st, const std::string& error_msg) {
    std::cout << "status=" << statusName(st);
    if (!error_msg.empty()) std::cout << " error_msg=\"" << error_msg << "\"";
    std::cout << std::endl;
    return st == kvrpc::OK ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 5) { usage(argv[0]); return 2; }

    const std::string host = argv[1];
    const uint16_t port = static_cast<uint16_t>(std::atoi(argv[2]));
    const std::string cmd = argv[3];
    const std::string key = argv[4];

    const bool isGet = (cmd == "get"), isPut = (cmd == "put"), isDel = (cmd == "delete");
    if ((!isGet && !isPut && !isDel) || (isPut && argc < 6)) {
        usage(argv[0]);
        return 2;
    }

    RpcSyncClient client(host, port);
    if (!client.connect()) {
        std::cerr << "connect " << host << ":" << port << " failed" << std::endl;
        return 1;
    }

    // —— 组内层请求 → 塞进 RpcRequest.payload(双层 proto 结构)——
    RpcRequest req;
    std::string method;
    if (isGet) {
        kvrpc::GetRequest r; r.set_key(key);
        req.set_payload(r.SerializeAsString());
        method = "Get";
    } else if (isPut) {
        kvrpc::PutRequest r; r.set_key(key); r.set_value(argv[5]);
        req.set_payload(r.SerializeAsString());
        method = "Put";
    } else {
        kvrpc::DeleteRequest r; r.set_key(key);
        req.set_payload(r.SerializeAsString());
        method = "Delete";
    }

    try {
        RpcResponse resp = client.call("KVService", method, req, 5000);
        if (!resp.success()) {
            // 框架层失败:服务/方法不存在、parse 失败、超时等
            std::cerr << "rpc failed: " << resp.error_msg() << std::endl;
            return 1;
        }

        if (isGet) {
            kvrpc::GetResponse r;
            if (!r.ParseFromString(resp.payload())) {
                std::cerr << "parse GetResponse failed" << std::endl;
                return 1;
            }
            std::cout << "status=" << statusName(r.status());
            if (r.status() == kvrpc::OK) std::cout << " value=\"" << r.value() << "\"";
            if (!r.error_msg().empty()) std::cout << " error_msg=\"" << r.error_msg() << "\"";
            std::cout << std::endl;
            return r.status() == kvrpc::OK ? 0 : 1;
        }
        if (isPut) {
            kvrpc::PutResponse r;
            if (!r.ParseFromString(resp.payload())) {
                std::cerr << "parse PutResponse failed" << std::endl;
                return 1;
            }
            return report(r.status(), r.error_msg());
        }
        kvrpc::DeleteResponse r;
        if (!r.ParseFromString(resp.payload())) {
            std::cerr << "parse DeleteResponse failed" << std::endl;
            return 1;
        }
        return report(r.status(), r.error_msg());
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << std::endl;
        return 1;
    }
}
