/* mdo-command
{
  "id": "goal",
  "description": "设置或查看会话的长期目标",
  "argument_hint": "[目标 | pause | resume | edit | clear]",
  "effects": ["ui"],
  "requires_session": false
}
*/
#include "mdo/command.h"

MDO_EXPORT mdo_result mdoCommandRun(const mdo_command_context_v1* Context,
    const xvalue* Arguments, xvalue** Result)
{
    return mdoCommandCall(Context, "ui.goal", Arguments, Result);
}
