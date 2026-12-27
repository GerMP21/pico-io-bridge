// SPDX-License-Identifier: CC0-1.0
#ifndef _SUMP_H_
#define _SUMP_H_

// Number of its CDC port
#define CDC_LOGIC 2

void sump_task(void);
// When a program opens the port
void sump_open(void);

#endif
