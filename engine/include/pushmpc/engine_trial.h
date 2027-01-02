/* engine_trial.h: the one entry by which an installed module with engines of its own (pushmpc_engine, its side engines, pushmpc_vs) is measured without a
 * film. C only. The program that measures (app/components/measure.h) loads the module in a child process and calls it once per trial: it tries the first cost
 * of its engines that this PC has no figure of, writes what it took into the one store (platform/store/cost_file.h) and returns a TrialStep::Is
 * (logic/measure/trial.h). runs: how many a figure needs; given: the costs given up, comma-separated; pc: what the trials' state is for;
 * say(word, text): "open" <cost> before it runs, or <driver> before it is opened and "opened" <driver> after, "missing" <cost> when it gave no figure, "log" <text>.
 * A program with engines of its own (the capture program) is started for each trial:  <program> --trial <runs> --ids <given> --pc <pc>. It prints each word with its
 * text as a line and ends with PUSHMPC_TRIAL_EXIT and the step; any other code: it broke. */
#ifndef PUSHMPC_ENGINE_TRIAL_H
#define PUSHMPC_ENGINE_TRIAL_H
#define PUSHMPC_ENGINE_TRIAL "pushmpc_engine_trial"
#define PUSHMPC_TRIAL_EXIT 100
#ifdef __cplusplus
extern "C" {
#endif
typedef void (*pushmpc_trial_say_fn)(const char* word, const char* text);
typedef int (*pushmpc_engine_trial_fn)(int runs, const char* given, const char* pc, pushmpc_trial_say_fn say);
#ifdef __cplusplus
}
#endif
#endif
