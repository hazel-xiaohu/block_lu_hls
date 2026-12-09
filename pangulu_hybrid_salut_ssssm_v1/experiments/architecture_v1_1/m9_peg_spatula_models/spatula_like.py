"""Spatula-like 16x16 wavefront schedules and 64-lane folded timing."""

import math, random, ctypes, collections
N = 16
fma = ctypes.CDLL('libm.so.6').fma
fma.argtypes = (ctypes.c_double,) * 3
fma.restype = ctypes.c_double

def mat(fn):
    return [[fn(i, j) for j in range(N)] for i in range(N)]

def tr(A):
    return list(map(list, zip(*A)))

def mm(A, B):
    return mat(lambda i, j: math.fsum((A[i][k] * B[k][j] for k in range(N))))

def err(A, B):
    return max((abs(a - b) for (x, y) in zip(A, B) for (a, b) in zip(x, y)))

def cp(A):
    return [x[:] for x in A]

def data(seed):
    r = random.Random(seed)
    A = mat(lambda i, j: r.uniform(-0.25, 0.25) + (5 if i == j else 0))
    X = mat(lambda i, j: r.uniform(-1, 1))
    L = mat(lambda i, j: 0.0 if i < j else 1.0 if i == j else A[i][j])
    U = mat(lambda i, j: A[i][j] if i <= j else 0.0)
    return (A, X, L, U)

class Trace:

    def __init__(self):
        self.res = collections.defaultdict(set)
        self.up = 0
        self.end = 0

    def take(self, key, t, length=1):
        s = self.res[key]
        while any((x in s for x in range(t, t + length))):
            t += 1
        s.update(range(t, t + length))
        self.end = max(self.end, t + length)
        return t

    def mac(self, i, j, t, upd=True):
        self.up += upd
        return self.take(('cell', i, j), t) + 1

    def hop(self, a, b, t):
        return self.take(('edge', a, b), t) + 1

def gem(A, X):
    q = Trace()
    C = mat(lambda i, j: 0.0)
    for k in range(N):
        for i in range(N):
            for j in range(N):
                t = i + j + k
                if q.mac(i, j, t) != t + 1:
                    raise ValueError("Unexpected GEMM cell conflict")
                C[i][j] = fma(A[i][k], X[k][j], C[i][j])
    return (q, err(C, mm(A, X)))

def solve(M, B, X, R, unit, D):
    # One right-hand side per row. Partial sums travel east, coefficients south.
    q = Trace()
    answer = [[0.0] * R for _ in range(N)]
    for r in range(R):
        ready = [0] * N
        for i in range(N):
            val = B[i][r]
            t = i + r
            for k in range(i):
                t = max(t, ready[k])
                e = q.mac(r, k, t)
                val = fma(-M[i][k], answer[k][r], val)
                t = q.hop((r, k), (r, k + 1), e)
                if r and q.hop((r - 1, k), (r, k), e - 2) != e - 1:
                    raise ValueError("Unexpected triangular coefficient link conflict")
            if not unit:
                t = max(t, i + D + i + r)
                t = q.mac(r, i, t, False)
                val *= 1 / M[i][i]
            ready[i] = t
            answer[i][r] = val
            q.end = max(q.end, t)
    return (q, max((abs(answer[i][r] - X[i][r]) for i in range(N) for r in range(R))))

def lu(A, D, ideal_corner=False):
    # Move the pivot to the reciprocal unit and return it on the diagonal links.
    q = Trace()
    W = cp(A)
    ready = mat(lambda i, j: 0)
    for k in range(N - 1):
        t = ready[k][k]
        for z in range(0 if ideal_corner else k, 0, -1):
            t = q.hop((z, z), (z - 1, z - 1), t)
        t = q.take(('divide',), t) + D
        inv = 1 / W[k][k]
        for z in range(0 if ideal_corner else k):
            t = q.hop((z, z), (z + 1, z + 1), t)
        le = {}
        ue = {}
        for i in range(k + 1, N):
            t = q.hop((i - 1, k), (i, k), t)
            le[i] = q.mac(i, k, max(t, ready[i][k]), False)
            W[i][k] *= inv
        for j in range(k + 1, N):
            ue[j] = ready[k][j]
        for i in range(k + 1, N):
            l = le[i]
            for j in range(k + 1, N):
                l = q.hop((i, j - 1), (i, j), l)
                ue[j] = q.hop((i - 1, j), (i, j), ue[j])
                ready[i][j] = q.mac(i, j, max(l, ue[j], ready[i][j]))
                W[i][j] = fma(-W[i][k], W[k][j], W[i][j])
    L = mat(lambda i, j: W[i][j] if i > j else float(i == j))
    U = mat(lambda i, j: W[i][j] if i <= j else 0.0)
    return (q, err(A, mm(L, U)))

def folded_duration(trace):
    """One physical 4x16 stripe serves four logical stripes in distinct phases."""
    stripes = [set() for _ in range(trace.end)]
    for key, ticks in trace.res.items():
        if key[0] == "cell":
            for tick in ticks:
                stripes[tick].add(key[1] // 4)
    return sum(max(1, len(active)) for active in stripes)


def kernel_costs(folded):
    """Return costs for LU/left solve/right solve/GEMM and the GEMM restart cost."""
    a, x, lower, upper = data(0)
    kernels = [
        lu(a, 8), solve(lower, mm(lower, x), x, 16, True, 8),
        solve(tr(upper), tr(mm(x, upper)), tr(x), 16, False, 8), gem(a, x)
    ]
    ideal_lu = lu(a, 8, ideal_corner=True)
    if max(error for _, error in kernels + [ideal_lu]) >= 1e-12:
        raise ValueError("Dense microkernel numerical check failed")
    duration = folded_duration if folded else lambda trace: trace.end
    normal = tuple(duration(trace) for trace, _ in kernels)
    optimistic = (duration(ideal_lu[0]), *normal[1:])
    # Compare a two-pair continuous GEMM wavefront with two isolated calls.
    pair = Trace()
    for k in range(2 * N):
        for i in range(N):
            for j in range(N):
                pair.mac(i, j, i + j + k)
    return normal, optimistic, 2 * normal[-1] - duration(pair)


def compute_cycles(tile, costs, optimistic):
    normal_cost, optimistic_cost, restart = costs
    if optimistic:
        ticks = sum(a*b for a, b in zip(tile.active, optimistic_cost))
        if tile.op == 3:
            ticks -= restart * (tile.active[3] - tile.gemm_destinations)
        return ticks
    return sum(a*b for a, b in zip(tile.calls, normal_cost))
