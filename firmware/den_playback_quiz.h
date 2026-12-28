/* den_playback_quiz.h — the quiz module's contract: the one service entry
 * the bridge's pass polls. */

#ifndef DEN_PLAYBACK_QUIZ_H_INCLUDED
#define DEN_PLAYBACK_QUIZ_H_INCLUDED

#include "den_playback_bridge.h"

/* Inside the playback family: what this module gives its siblings. */

int den_playback_quiz_service(den_playback_bridge *b);

#endif /* DEN_PLAYBACK_QUIZ_H_INCLUDED */
