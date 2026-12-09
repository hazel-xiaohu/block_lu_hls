"""Compile fixed-pattern local GESSM descriptors. Only L presence and A structure affect scheduling."""
from allocate import assign_columns

def schedule(a_masks, l_masks, rows, cols, pes=4):
    if not (1 <= rows <= 64 and 1 <= cols <= 64):
        raise ValueError("GESSM extents outside one tile")
    steps=[{} for _ in range(64)]
    extent=(1<<rows)-1
    for j in range(cols):
        reachable=a_masks[j] & extent
        for k in range(rows):
            if reachable & (1<<k):
                source=l_masks[k] & extent & ~((1<<k)-1)
                steps[j][k]=source
                # A newly updated row may become a coefficient even outside the stored A pattern.
                reachable |= source
    def overlap(a,b):
        shared=a.keys() & b.keys()
        return sum((a[k] & b[k]).bit_count() for k in shared),len(shared)
    groups,mapping=assign_columns(steps,pes,overlap)
    commands=[]
    ops=[[] for _ in range(pes)]
    for group in groups:
        for k in sorted(set().union(*(steps[j] for j in group))):
            users=0
            rows_needed=l_masks[k] & extent & ~((1<<k)-1)
            for j in group:
                if k not in steps[j]:
                    continue
                physical=mapping[j]
                pe=physical%pes
                users |= 1<<pe
                has_diag=(rows_needed>>k)&1
                # Empty L(:,k) still requires a runtime coefficient/diagonal check.
                seq=len(commands) if rows_needed else 0xffff
                ops[pe].append((seq,physical,(has_diag<<6)|k,rows_needed & ~(1<<k)))
            if rows_needed:
                commands.append((k,users,rows_needed))
    return mapping,commands,ops
