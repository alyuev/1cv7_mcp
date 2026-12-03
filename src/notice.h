// notice.h - the user sees that the agent works: a badge at the toolbar row of the main window (agent connected /
// busy), a banner under the toolbars with the current action, a card in the middle before the agent ends the
// session (countdown + Cancel). Main thread only. Texts are UTF-8. Source encoding: ASCII.
#ifndef MCP_NOTICE_H
#define MCP_NOTICE_H

#include <string>

extern bool g_mcpBadge;        // setting Badge: the badge
extern bool g_mcpBanner;       // setting Banner: the banner with the current action
extern bool g_mcpBannerMenu;   // setting BannerInMenu: the banner in the menu bar left of the badge
extern bool g_mcpConfirmExit;  // setting ConfirmExit: the card waits 5 s and can be cancelled

// a tool starts in the main thread: badge -> busy; banner (when action is not empty) shows the action.
// Drawn at once, before the tool runs (the main thread is busy until it ends).
void McpNoticeBegin(const std::string& action, const std::string& badgeLabel);
void McpNoticePoke();  // every 2 s: the badge shows up / goes away with the link to the broker
void McpNoticeEnd();  // the tool ended: badge -> idle, the banner stays a little and fades

struct McpExitTexts {
    std::string title, note, countFmt, closing, cancel;  // countFmt: "... %d ..." (seconds left)
};
// before the agent's code ends the session: a card in the middle of the main window, topmost; the taskbar button
// flashes when 1C is not in front. With g_mcpConfirmExit: 5 s countdown and Cancel - returns false when cancelled;
// without: the card stays 1.5 s and the code runs.
bool McpNoticeConfirmExit(const McpExitTexts& t);

void McpNoticeExitDone();  // the code ran and 1C is still here (no exit after all): hide the card
void McpNoticeStop();  // the server stops: hide everything

#endif
