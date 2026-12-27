/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
#ifndef MYOS_JOB_POLICY_H
#define MYOS_JOB_POLICY_H

#define MYOS_JOB_ACTIVE_PROCESS       0x0008u
#define MYOS_JOB_PROCESS_MEMORY       0x0100u
#define MYOS_JOB_NO_FAULT_DIALOG      0x0400u
#define MYOS_JOB_KILL_ON_CLOSE        0x2000u
#define MYOS_JOB_LIMIT_MASK (MYOS_JOB_ACTIVE_PROCESS | MYOS_JOB_PROCESS_MEMORY | MYOS_JOB_NO_FAULT_DIALOG | MYOS_JOB_KILL_ON_CLOSE)

#define MYOS_JOB_USER_HANDLES         0x01u
#define MYOS_JOB_READ_CLIPBOARD       0x02u
#define MYOS_JOB_WRITE_CLIPBOARD      0x04u
#define MYOS_JOB_SYSTEM_PARAMETERS    0x08u
#define MYOS_JOB_DISPLAY_SETTINGS     0x10u
#define MYOS_JOB_GLOBAL_ATOMS         0x20u
#define MYOS_JOB_DESKTOP              0x40u
#define MYOS_JOB_EXIT_WINDOWS         0x80u
#define MYOS_JOB_UI_MASK (MYOS_JOB_USER_HANDLES | MYOS_JOB_READ_CLIPBOARD | MYOS_JOB_WRITE_CLIPBOARD | MYOS_JOB_SYSTEM_PARAMETERS | \
                          MYOS_JOB_DISPLAY_SETTINGS | MYOS_JOB_GLOBAL_ATOMS | MYOS_JOB_DESKTOP | MYOS_JOB_EXIT_WINDOWS)

/* The USER and NT atom tables are independent and last for the job lifetime. */
#include <stdint.h>
enum myos_job_atom_op { MYOS_ATOM_ADD, MYOS_ATOM_FIND, MYOS_ATOM_NAME, MYOS_ATOM_DELETE };
enum { MYOS_JOB_ATOM_DEFAULT = 1 }; /* caller uses its ordinary atom table */
typedef struct myos_job_atom_req {
    uint16_t atom, length, references, user_table;
    uint16_t name[255];
} myos_job_atom_req_t;

#endif
