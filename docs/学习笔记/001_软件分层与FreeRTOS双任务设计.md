# 01｜软件分层与 FreeRTOS 双任务设计图解

**分层决定谁负责，任务决定谁能独立运行，通信方式取决于哪些信息可以丢。** 饮水机器人已选双任务。下图中的队列参数和调度属于设计示例，待上板验证。[项目决策](../技术决策.md)

<a id="patterns"></a>
## 1 · 同一套业务，四种架构怎么选？

![单循环串行调用、双任务共享内存、双向队列和发布订阅的对照图](figures/patterns.svg)

| 选择信号 | 优先考虑 | 最容易踩的坑 |
|---|---|---|
| 每步耗时短，顺序执行即可 | A · 超级循环 | 一次同步写 Flash 拖慢下一轮触摸处理 |
| 两个任务需要共享大块数据 | B · 共享内存 | 同核也能抢占。`volatile` 无法保证次数和截止点一起更新 |
| UI 提交操作，业务独占记录 | C · 双向队列 | 把操作也当最新值覆盖，可能丢掉一次保存 |
| UI、音频、同步都要收到同一事件 | D · 发布订阅 | 多个任务读同一普通队列会竞争消费，无法广播 |

D 可以与 C 组合。以后要通知多个模块，可保留 UI → App 的命令队列，只把「饮水已记录」发布给订阅者。参阅[乐鑫事件循环](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32s3/api-reference/system/esp_event.html)。

<a id="tasks"></a>
## 2 · 为什么 App 优先级更高，UI 还能刷新？

![同核 40 ms 调度图。上图为消息唤醒抢占，中图为同优先级轮转，下图为忙轮询导致饥饿](figures/scheduling.svg)

**读图先看谁就绪，再看优先级。** 彩色表示占用 CPU，灰色表示未运行。图 A 两条泳道同时为灰色时，该核可运行 Idle 或其他任务。

| 对比 | 改变了什么 | 可以推导出什么 |
|---|---|---|
| A → B | 两个任务同优先级且持续就绪 | 轮转才成为关键。10 ms 的 Tick 不保证每个任务都能分到 10 ms |
| A → C | 保持 App P3、UI P2，只把阻塞接收改成忙轮询 | UI 饥饿时先查高优先级循环有没有真正阻塞。`taskYIELD()` 也不能保证低优先级任务运行 |

[官方调度图 · 固定优先级](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32s3/api-reference/system/freertos_idf.html#fixed-priority) · [时间片与多核轮转](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32s3/api-reference/system/freertos_idf.html#time-slicing) · [工程中的两个循环](../../ESP32-S3-Touch-LCD-2.8-Test/main/main.c#L105)

<a id="layers"></a>
## 3 · 如何把分层落实到两个任务？

![两列分别为 UI 和 App，纵向展示各自模块依赖，横向展示事件与快照](figures/layers.svg)

<a id="messages"></a>
**选队列先做一个判断：如果跳过中间两条消息，最终结果还对吗？**

| 方向 | 连续三条消息 | 接收方需要什么 | 初始方案 |
|---|---|---|---|
| UI → App | 保存 45 分 → 确认 → 保存 60 分 | 按序处理每个请求 | [FIFO · 8 项](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32s3/api-reference/system/freertos_idf.html#c.xQueueSend)，队满提示重试 |
| App → UI | 59:59 → 59:58 → 59:57 | 只显示 59:57 | [覆盖队列 · 1 项](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32s3/api-reference/system/freertos_idf.html#c.xQueueOverwrite)，每次发完整快照 |

保存结果和开心表情容易被下一帧覆盖。快照保留最近保存请求号及结果、确认序号及时间。队列按值复制，发送指针时只复制地址。

<a id="fsm"></a>
## 4 · 允许提前喝水后，旧的防重规则为什么失效？

```mermaid
stateDiagram-v2
    state "计时中" as Counting
    state "等待确认" as Reminding
    [*] --> Counting : 加载已保存间隔
    Counting --> Counting : 提前确认，加一并换轮
    Counting --> Reminding : 到点亮屏，次数不变
    Reminding --> Counting : 确认，加一并换轮
```

| 09:00 开始，间隔 60 分钟 | 轮次 | 次数 | 截止点与防重处理 |
|---|---|---:|---|
| 09:40 提前确认 | 7 → 8 | 0 → 1 | 10:00 改为 10:40 |
| 重复消息仍带 7 | 8 | 1 | App 拒绝旧轮次 |
| 第二击已带 8 | 8 | 1 | 需要 UI 等待释放并抑制连点 |

**设置页和业务状态分开。** 用户编辑草稿时，后台仍在计时。用[单调时间](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32s3/api-reference/system/esp_timer.html)算 `截止点 = 确认时刻 + 间隔`，动画和页面刷新不参与计时。

<a id="timing"></a>
## 5 · 触摸延迟，先查哪一段？

| 手指 → 屏幕 | 时序参数与设计 | 观察点 |
|---|---|---|
| 触摸采样 → 点击回调 | 默认 30 ms 读一次输入 | [CST328 回调](../../ESP32-S3-Touch-LCD-2.8-Test/main/LVGL_Driver/LVGL_Driver.c#L40)与手指释放时间 |
| 回调 → App → UI | RTOS Tick 10 ms，队列可提前唤醒 | 记录发送、接收和发布时刻，见图 2A |
| UI → 屏幕 | LVGL 时基 2 ms，任务每轮后延时约 10 ms，默认刷新检查 30 ms | 对照[时基回调](../../ESP32-S3-Touch-LCD-2.8-Test/main/LVGL_Driver/LVGL_Driver.c#L125)、[配置](../../ESP32-S3-Touch-LCD-2.8-Test/sdkconfig)和 SPI 传输完成时刻 |

<a id="practice"></a>
**上板验证**　先预测图 2A 的日志顺序。双任务实现后在同核记录 UI 发送前、App 收到、UI 发送返回后三个时间戳。若 App 原本阻塞在空队列且优先级更高，观察它能否在 UI 发送返回前运行。先缓存再打印，减少串口干扰。
