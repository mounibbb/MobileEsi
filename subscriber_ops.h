/* TP operation 2: insert / delete / update a subscriber */
#ifndef SUBSCRIBER_OPS_H
#define SUBSCRIBER_OPS_H
#include "index_manager.h"

OpResult addSubscriber(Database *db, const Subscriber *s);
OpResult modifySubscriber(Database *db, const Subscriber *s);  /* phoneNum is fixed */
/* Refused while a communication is ongoing. Also removes the subscriber's
 * communications and connections. */
OpResult removeSubscriber(Database *db, const char *phone);
#endif
