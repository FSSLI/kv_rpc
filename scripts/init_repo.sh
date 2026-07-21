#!/usr/bin/env bash
# scripts/init_repo.sh — 把 kv_rpc 模板初始化成 Git 仓库 + 配好两个 submodule + 首次提交
#
# 用法:
#   1. 先在 GitHub 上创建一个空仓库 FSSLI/kv_rpc(不要勾选 README/license/.gitignore,我们自己带)
#   2. 把本模板解压到一个新目录,比如 mkdir kv_rpc && tar -xzf kv_rpc_template.tar.gz -C kv_rpc
#   3. cd kv_rpc
#   4. bash scripts/init_repo.sh
#   5. 按脚本末尾提示,git remote add origin <你的仓库 URL> + git push -u origin main
#
# 可选环境变量:
#   REPO_BRANCH=main           初始分支名(默认 main)
#   RPC_FRAMEWORK_REPO=...     覆盖 rpc_framework submodule 仓库 URL
#   KV_ENGINE_REPO=...         覆盖 kv_engine submodule 仓库 URL
#
# 设计:脚本假定 FSSLI/rpc_framework 和 FSSLI/kv_engine 已经在 GitHub 上(都已推过)。
#       本脚本不负责创建 GitHub 仓库本身——那个必须先在网页上(或 gh repo create)建好空仓库。

set -euo pipefail

cd "$(dirname "$0")/.."   # 仓库根目录
REPO_BRANCH="${REPO_BRANCH:-main}"
RPC_FRAMEWORK_REPO="${RPC_FRAMEWORK_REPO:-https://github.com/FSSLI/rpc_framework.git}"
KV_ENGINE_REPO="${KV_ENGINE_REPO:-https://github.com/FSSLI/kv_engine.git}"

echo "==> 1/5 检查工作目录干净"
if ! git rev-parse --is-inside-work-tree >/dev/null 2>&1; then
    echo "  当前目录不是 git 仓库——执行 git init"
    git init -b "${REPO_BRANCH}"
else
    BRANCH=$(git symbolic-ref --short HEAD 2>/dev/null || echo "HEAD")
    echo "  已是 git 仓库(分支 ${BRANCH}),跳过 git init"
fi

# 防止已有内容污染 submodule
if [ -d third_party/rpc_framework ] && [ "$(ls -A third_party/rpc_framework 2>/dev/null)" ]; then
    echo "!! third_party/rpc_framework 已有内容,跳过 submodule add(如需重建请先 rm -rf third_party)"
elif [ -f .gitmodules ] && grep -q "rpc_framework" .gitmodules 2>/dev/null; then
    echo "  submodule rpc_framework 已在 .gitmodules 注册,跳过"
else
    echo "==> 2/5 添加 submodule: rpc_framework"
    git submodule add "${RPC_FRAMEWORK_REPO}" third_party/rpc_framework
fi

if [ -d third_party/kv_engine ] && [ "$(ls -A third_party/kv_engine 2>/dev/null)" ]; then
    echo "!! third_party/kv_engine 已有内容,跳过 submodule add(如需重建请先 rm -rf third_party)"
elif [ -f .gitmodules ] && grep -q "kv_engine" .gitmodules 2>/dev/null; then
    echo "  submodule kv_engine 已在 .gitmodules 注册,跳过"
else
    echo "==> 3/5 添加 submodule: kv_engine"
    git submodule add "${KV_ENGINE_REPO}" third_party/kv_engine
fi

# 把 .gitmodules 之外的东西暂存(submodule add 已经 stage 了 .gitmodules + 各自目录的 gitlink)
git add -A

echo "==> 4/5 首次提交"
if git diff --cached --quiet; then
    echo "  暂存区为空,跳过 commit"
else
    git commit -m "init: kv_rpc — RPC framework x KV engine integration

- proto/kv_service.proto: Get/Put/Delete + double-layer error model
- src/kv_service.{h,cc}: thin stateless RpcService adapter
- bench/bench_kv_client.cc: multi-threaded network bench (ops/s + p50/p99)
- tests/test_kv_rpc_e2e.cc: 8 CASE end-to-end (must Debug build)
- third_party/{rpc_framework, kv_engine}: git submodules
"
fi

cat <<'NEXT'

==> 5/5 推到 GitHub

   在 GitHub 网页(或 `gh repo create FSSLI/kv_rpc --public --source=. --remote=origin`)创建空仓库
   FSSLI/kv_rpc(不要勾选 README/license/.gitignore),然后:

       git remote add origin git@github.com:FSSLI/kv_rpc.git   # 或 HTTPS
       git push -u origin main

   首次 push 后,submodule 在 GitHub 上显示为灰色链接——访客 clone 必须 --recursive:

       git clone --recursive https://github.com/FSSLI/kv_rpc.git

==> 本地编译验证(可选,确认一切就绪)

       sudo apt install -y protobuf-compiler libprotobuf-dev
       mkdir build && cd build
       cmake .. -DCMAKE_BUILD_TYPE=Debug
       make -j$(nproc)
       ./test_kv_rpc_e2e          # 必须 Debug,Release 的 -DNDEBUG 禁 assert 会假绿
       ./kv_server /tmp/x 9001 &  # 另一终端跑 ./bench_kv_client 127.0.0.1 9001

DONE
NEXT
