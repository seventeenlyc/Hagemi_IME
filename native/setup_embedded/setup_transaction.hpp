#pragma once
enum class Action { install,remove,verify };
enum class Exit : int { ok=0,invalid=2,denied=3,blocked=4,reverted=5,cleanup_pending=6,runtime_present=7 };
int invoke_fixed_setup(Action action);
