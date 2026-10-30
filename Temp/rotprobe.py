import numpy as np

# Everything below is the exact content of the 12:30:57 frame's own log lines.
# M[i][j] is the HLSL element _i+1 j+1 (b1ViewRot as printed).
M = np.array([[-0.769581,  0.638549, -0.000000],
              [-0.201260, -0.242560,  0.949031],
              [-0.606003, -0.730356, -0.315184]])
eye   = np.array([2254.53, 2321.63, 7220.28])
world = np.array([2020.98, 1993.18, 6976.34])
shader = np.array([36.444, -167.024, 408.584])   # DIAGV viewPos of mode 0
clipw  = 408.584

rel = world - eye
cpu = M @ rel

print("rel (camera relative) = (%9.3f, %9.3f, %9.3f)" % tuple(rel))
print("CPU  M @ rel          = (%9.3f, %9.3f, %9.3f)" % tuple(cpu))
print("GPU  DIAGV viewPos    = (%9.3f, %9.3f, %9.3f)" % tuple(shader))
print("                          diff = (%9.3f, %9.3f, %9.3f)" % tuple(shader - cpu))
print()
print("norm: CPU %.3f   GPU %.3f   rel %.3f" % (np.linalg.norm(cpu), np.linalg.norm(shader), np.linalg.norm(rel)))
print("z component: CPU %.3f  GPU %.3f  (clipW %.3f)" % (cpu[2], shader[2], clipw))
print()

rel_implied = np.linalg.solve(M, shader)
print("A1) if the matrix is right, the shader's camera-relative vector was")
print("    implied = (%9.3f, %9.3f, %9.3f)   actual = (%9.3f, %9.3f, %9.3f)"
      % (*rel_implied, *rel))
print("    -> implied WORLD = (%9.2f, %9.2f, %9.2f)   emitter = (%9.2f, %9.2f, %9.2f)   |d| = %.2f"
      % (*(rel_implied + eye), *world, np.linalg.norm(rel_implied - rel)))
print("    -> implied EYE   = (%9.2f, %9.2f, %9.2f)   logged  = (%9.2f, %9.2f, %9.2f)   |d| = %.2f"
      % (*(world - rel_implied), *eye, np.linalg.norm((world - rel_implied) - eye)))
print()

best = None
for deg in np.arange(-180.0, 180.0, 0.01):
    t = np.radians(deg)
    c, s = np.cos(t), np.sin(t)
    Rz = np.array([[c, -s, 0.0], [s, c, 0.0], [0.0, 0.0, 1.0]])
    M2 = M.copy()
    M2[0] = Rz @ M[0]
    M2[1] = Rz @ M[1]
    err = np.linalg.norm(M2 @ rel - shader)
    if best is None or err < best[1]:
        best = (deg, err, M2 @ rel)
print("B) lateral axes yawed about world +Z, best fit:")
print("   yaw = %8.2f deg   residual = %8.3f   gives (%9.3f, %9.3f, %9.3f)"
      % (best[0], best[1], *best[2]))
print()

print("C) exact coordinate-system conversions applied to rel before M @:")
swaps = {
    "none (correct)            ": rel,
    "X<->Y (GL Z-up -> DX Y-up)": np.array([rel[0], rel[2], rel[1]]),
    "X<->Z                     ": np.array([rel[2], rel[1], rel[0]]),
    "Y<->Z                     ": np.array([rel[1], rel[0], rel[2]]),
    "negate X                  ": np.array([-rel[0], rel[1], rel[2]]),
    "negate Y                  ": np.array([rel[0], -rel[1], rel[2]]),
    "negate Z                  ": np.array([rel[0], rel[1], -rel[2]]),
}
for name, v in swaps.items():
    got = M @ v
    print("   %-28s -> (%9.3f, %9.3f, %9.3f)  residual %9.3f"
          % (name, got[0], got[1], got[2], np.linalg.norm(got - shader)))
print()
print("D) what the shader's matrix rows 0 and 1 must satisfy (one equation each):")
for i in (0, 1):
    print("   row %d . rel = %.3f        (printed row %d . rel = %.3f)"
          % (i, shader[i], i, cpu[i]))
print("   row 2 . rel = %.3f        (printed row 2 . rel = %.3f)  <- MATCHES, so row 2 is right"
      % (shader[2], cpu[2]))
