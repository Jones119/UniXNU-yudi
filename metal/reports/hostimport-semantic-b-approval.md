# HostImport 语义 B owner 批准记录

- 批准人：gaojie（团队 owner）
- 批准日期：2026-12-18
- 批准对象：
  - 补丁文件：`metal/patches/adreno740-hostimport-semantic-b.patch`（134 行）
  - 补丁所在提交：`fa4e279`（分支 `agent/s3-hostimport-semantic-b`）
  - 补丁 SHA-256：`f2f1ef2349046742c48a05c6b7eff9bdbc41fb130571d7d1551c2b40ac32c883`
  - 目标源码基线：`UniXNU/Adreno740` @ `2962e289c9690aeb668072c170679e6fb28bf8de`（tree `76d86591a0f060d619e12d6c99291af4718ebf59`）
- 关联文档：`metal/reports/hostimport-semantic-b-owner-brief.md`（方案、失败模式、回滚与未验证项）

## 批准范围

- 批准 HostImport 语义 B 的设计：核心 `query()` 清除 `NativeAdrenoParamsHostImport`，只有带调用任务的 AGX 外部方法 wrapper 在成功 Query 回复上声明 HostImport，并与 `dispatch(16)` 的接受入口保持一致；mailbox 与独立 service 保持不支持。
- 批准上述补丁内容，可用于用户本机的临时 Adreno740 工作树应用与本地构建验证。
- 本批准**不等于**硬件、GPU、Metal、IOSurface 或呈现验证；也**不包含**组件 pin/submodule 更新授权。

## 明确未授权事项

- 不得修改 `Adreno740`、`AdrenoMetal` 的组件 pin 或 submodule，不更新 `components.toml`、`unixnu.lock` 或任何 gitlink。
- 不得进行任何真机操作（刷写、启动、重启、读日志、恢复分区等）。
- 不得放宽任何 evidence eligibility（包括 `scoped_transfer_eligible`、`global_commit_eligible`、`stage31_release_eligible` 等）；不得把本批准或静态检查表述为硬件、Metal 渲染、IOSurface 导入或呈现成功。
- 不因本批准自动合并或 push；集成与合并仍由协调者按 S4 复核流程处理。

## 本地应用步骤（仅用于用户本机构建验证）

以下步骤只修改临时/本地 Adreno740 工作树，不更新组件 pin，也不提交新组件版本：

```sh
# 1. 确认目标工作树
git -C <Adreno740工作树> rev-parse HEAD
# 期望：2962e289c9690aeb668072c170679e6fb28bf8de
git -C <Adreno740工作树> rev-parse HEAD^{tree}
# 期望：76d86591a0f060d619e12d6c99291af4718ebf59

# 2. 检查并应用补丁
git -C <Adreno740工作树> apply --check <设备仓>/metal/patches/adreno740-hostimport-semantic-b.patch
git -C <Adreno740工作树> apply <设备仓>/metal/patches/adreno740-hostimport-semantic-b.patch

# 3. 核对预期改动与空白错误
git -C <Adreno740工作树> diff --stat
# 期望：6 files changed, 31 insertions(+), 9 deletions(-)
git -C <Adreno740工作树> diff --check   # 期望 rc=0
```

回滚方式（仍只在本地 Adreno740 工作树内）：

```sh
git -C <Adreno740工作树> apply -R <设备仓>/metal/patches/adreno740-hostimport-semantic-b.patch
# 或仅在确认没有其他本地改动时：
git -C <Adreno740工作树> checkout -- .
```

**注意：以上 `git apply`/`git apply -R` 只是在本地 Adreno740 源码树应用或撤销补丁，不是组件 pin 更新。**

## 验证现状（批准对象保持静态状态）

- `python3 metal/tests/check_evidence_boundaries.py`：rc=0；硬件/Metal/IOSurface 成功标志保持 `false`。
- `python3 metal/tests/check_hostimport_semantic_b.py`：rc=0；在临时目录 checkout Adreno740 pin 后真实 `git apply` 语义 B 补丁，并运行现有 `check_abi_contract.py` 静态/ABI 检查。
- 环境限制：沙箱没有 C++ 编译器，也没有 macOS framework（Metal/QuartzCore/IOGPU 等）；未编译 Adreno740 host 测试，未构建内核、镜像或 macOS framework 二进制。后续构建验证由用户在本地环境完成。
