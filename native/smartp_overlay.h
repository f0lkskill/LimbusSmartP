/* 独立线程绘制的「但丁思考中」提示框。
 *
 * 决策/写回期间游戏主线程会被阻塞，游戏自己的 UI 无法重绘；这里用一条独立
 * 的 Win32 窗口线程画一个置顶小提示（不抢焦点、不挡鼠标），即使游戏线程
 * 卡住，DWM 仍会把这个小窗合成出来 —— 对应 BattleSnark「用自建悬浮层提示
 * 状态」的思路，但完全独立于游戏渲染，不需要 il2cpp。
 */
#pragma once

namespace smartp {

void OverlayShow(const wchar_t *text);
void OverlayHide();

}  // namespace smartp
