/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
/* rangetree.h - ranges of addresses in order, with a quick answer to "does anything lie here?"
 *
 * A treap: a search tree by start address whose shape comes from random numbers, so it stays flat whatever order the ranges come in.  Each node knows
 * the highest end below it.  Ranges may overlap (most users' do not).  A node is the first member of the caller's record; nothing is allocated here,
 * nothing recurses, and the caller does the locking.
 * For the address spaces of programs (mmap.c, vmm.c, syscall.c): these were lists of all programs' ranges together that were walked for every
 * reservation - 50 us with some programs open, 1 us on Windows.  build/rangetree_host/run.sh compares it with a plain list. */
#ifndef RANGETREE_H
#define RANGETREE_H

#include <stdint.h>

typedef struct rt_node {
    struct rt_node *left, *right, *parent;
    uint64_t addr, end;                 /* [addr, end) */
    uint64_t top;                       /* the highest end in this subtree */
    uint32_t prio;
    uint32_t user;                      /* the caller's */
} rt_node_t;

typedef struct { rt_node_t *root; uint32_t count, seed; } rt_tree_t;

static inline void rt_sum(rt_node_t *n)
{
    n->top = n->end;
    if (n->left && n->left->top > n->top) n->top = n->left->top;
    if (n->right && n->right->top > n->top) n->top = n->right->top;
}

static inline void rt_sum_up(rt_node_t *n)
{
    for (; n; n = n->parent) {
        uint64_t was = n->top;
        rt_sum(n);
        if (n->top == was) break;
    }
}

static inline void rt_rotate_up(rt_tree_t *t, rt_node_t *x)
{
    rt_node_t *p = x->parent, *g = p->parent, *mid;

    if (p->left == x) { mid = x->right; p->left = mid; x->right = p; }
    else              { mid = x->left; p->right = mid; x->left = p; }
    if (mid) mid->parent = p;
    p->parent = x;
    x->parent = g;
    if (!g) t->root = x;
    else if (g->left == p) g->left = x;
    else g->right = x;
    rt_sum(p);
    rt_sum(x);
}

static inline void rt_insert(rt_tree_t *t, rt_node_t *x, uint64_t addr, uint64_t end)
{
    rt_node_t **at = &t->root, *p = 0;

    t->seed ^= t->seed << 13; t->seed ^= t->seed >> 17; t->seed ^= t->seed << 5;
    if (!t->seed) t->seed = 0x9E3779B9u ^ (uint32_t)((uintptr_t)x >> 4);
    x->prio = t->seed;
    x->left = x->right = 0;
    x->addr = addr;
    x->end = x->top = end;
    while (*at) {
        p = *at;
        if (end > p->top) p->top = end;
        at = addr < p->addr ? &p->left : &p->right;
    }
    *at = x;
    x->parent = p;
    while (x->parent && x->parent->prio < x->prio) rt_rotate_up(t, x);
    t->count++;
}

static inline void rt_remove(rt_tree_t *t, rt_node_t *x)
{
    rt_node_t *p;

    while (x->left || x->right)
        rt_rotate_up(t, !x->left ? x->right : !x->right ? x->left : x->left->prio > x->right->prio ? x->left : x->right);
    p = x->parent;
    if (!p) t->root = 0;
    else if (p->left == x) p->left = 0;
    else p->right = 0;
    x->parent = 0;
    rt_sum_up(p);
    t->count--;
}

/* another start or end for a range in the tree */
static inline void rt_change(rt_tree_t *t, rt_node_t *x, uint64_t addr, uint64_t end)
{
    if (addr != x->addr) { rt_remove(t, x); rt_insert(t, x, addr, end); return; }
    x->end = end;
    rt_sum_up(x);
}

/* the lowest range that reaches into [lo, hi); 0 = none */
static inline rt_node_t *rt_overlap(const rt_tree_t *t, uint64_t lo, uint64_t hi)
{
    rt_node_t *n = t->root;

    while (n) {
        if (n->left && n->left->top > lo) n = n->left;
        else if (n->end > lo) return n->addr < hi ? n : 0;
        else n = n->right;
    }
    return 0;
}

/* the highest end of all ranges that reach into [lo, hi); 0 = none */
static inline uint64_t rt_overlap_end(const rt_tree_t *t, uint64_t lo, uint64_t hi)
{
    const rt_node_t *n = t->root;
    uint64_t best = 0;

    while (n) {
        if (n->addr >= hi) { n = n->left; continue; }
        if (n->end > best) best = n->end;
        if (n->left && n->left->top > best) best = n->left->top;
        n = n->right;
    }
    return best > lo ? best : 0;
}

/* the first range that starts at addr or behind it; 0 = none */
static inline rt_node_t *rt_from(const rt_tree_t *t, uint64_t addr)
{
    rt_node_t *n = t->root, *best = 0;

    while (n) {
        if (n->addr >= addr) { best = n; n = n->left; }
        else n = n->right;
    }
    return best;
}

/* the next one in the order of their starts */
static inline rt_node_t *rt_next(rt_node_t *n)
{
    if (n->right) {
        for (n = n->right; n->left; ) n = n->left;
        return n;
    }
    while (n->parent && n->parent->right == n) n = n->parent;
    return n->parent;
}

/* the range behind n (in order) that reaches into [lo, hi); 0 = none.  To see all: n = rt_overlap(), then this until 0. */
static inline rt_node_t *rt_overlap_next(rt_node_t *n, uint64_t lo, uint64_t hi)
{
    for (n = rt_next(n); n && n->addr < hi; n = rt_next(n)) if (n->end > lo) return n;
    return 0;
}

/* a range that starts exactly there; 0 = none */
static inline rt_node_t *rt_at(const rt_tree_t *t, uint64_t addr)
{
    rt_node_t *n = rt_from(t, addr);
    return n && n->addr == addr ? n : 0;
}

/* a range that holds all of [lo, hi); 0 = none */
static inline rt_node_t *rt_holding(const rt_tree_t *t, uint64_t lo, uint64_t hi)
{
    for (rt_node_t *n = rt_overlap(t, lo, lo + 1); n; n = rt_overlap_next(n, lo, lo + 1)) if (n->end >= hi) return n;
    return 0;
}

#endif
