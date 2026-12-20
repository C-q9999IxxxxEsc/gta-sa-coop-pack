# Mathematical Foundations for Autonomous Vehicle Driving in GTA San Andreas

> **Status:** Research & Architecture Specification (pre-implementation)
> **Target:** Classic GTA San Andreas 1.0 US (32-bit x86 Windows, CPU-only, deterministic C++20)
> **Context:** Replacing the heuristic driver ([driver_ai.cpp](../modpack/mods/ask-for-ride/driver_ai.cpp), [traffic_plan.cpp](../modpack/mods/ask-for-ride/traffic_plan.cpp)) and extending the isolated planning workspace ([world_snapshot.h](../modpack/mods/ask-for-ride/world_snapshot.h), [path_generation.h](../modpack/mods/ask-for-ride/path_generation.h)) with a mathematically principled motion planning and control architecture.

---

## Executive Summary

The existing production driver in `AskForRide.asi` combines Pure Pursuit, 7 static raycast whiskers, a discrete lane-shift decision state machine (`Cruise / Approach / Yield / Commit / Clear / Queue / Recover`), and a 3-stage stuck-recovery watchdog. Every new urban edge case—staggered queues, uphill downtown turns, oncoming vehicles, crossing traffic—has required adding timers, conflict codes, and special-case overrides. Meanwhile, the experimental C++ prototypes ([path_generation.cpp](../modpack/mods/ask-for-ride/path_generation.cpp), [spline_paths.cpp](../modpack/mods/ask-for-ride/spline_paths.cpp), [local_paths.cpp](../modpack/mods/ask-for-ride/local_paths.cpp)) isolated geometric path generation cleanly, but inherit a structural assumption that limits emergence: **separating spatial path generation, path scoring, speed selection, and reactive tracking into independent stages**.

From a mathematical perspective, urban autonomous driving is a **non-convex, constrained, receding-horizon spatiotemporal optimal control problem (OCP)**. Its difficulty splits cleanly along one fundamental boundary—not "path vs. control", but **discrete combinatorial topology vs. continuous smooth optimization**:

1. **Non-convex combinatorial topology (Global Front-End):** Choosing *which side* of an obstacle to pass, *whether* to follow/yield or overtake, or *when* a forward path is topologically blocked and requires a forward/reverse maneuver. Gradient-based optimizers cannot cross obstacle boundaries to switch homotopy classes.
2. **Continuous dynamically-feasible spatiotemporal optimization & feedback control (Local Back-End):** Given a coarse topological seed, simultaneously optimizing smooth positions, headings, velocities, accelerations, and steering rates over a receding time horizon subject to vehicle kinematics, tire friction limits, and time-varying collision avoidance—and executing the resulting plan with model-based closed-loop feedback.

### Core Recommendation

Adopt a **Homotopy-Guided Constrained Optimal Control Architecture** built on three tightly coupled, pure, deterministic modules:

1. **Local Environment & Prediction Layer:** Builds an elevation-filtered **2.5D local Euclidean Signed Distance Field (ESDF)** from static `WorldObject::solids` and a **road-graph-informed, uncertainty-bounded multi-modal motion predictor** for vehicles and pedestrians.
2. **Multi-Homotopy Spatiotemporal Front-End:** Generates a small set ($K \le 3$) of topologically distinct coarse spatiotemporal seeds:
   - *Seed 0 (Continuity):* The time-shifted optimal trajectory from the previous cycle.
   - *Seeds 1–2 (On-Road Spatiotemporal Search):* A lightweight **Conformal Spatiotemporal Lattice / Road-Corridor DP** (extending `local_paths.cpp` into $(s, d, t)$) that discovers distinct free homotopy classes (follow/yield, pass-left, pass-right, shoulder bypass).
   - *Fallback Seed (Unstructured / Blocked Recovery):* A **Bidirectional Hybrid A\*** with Reeds-Shepp analytic expansions on the local ESDF, triggered automatically when forward seeds are infeasible or fail to make progress—eliminating hand-coded reverse-recovery state machines.
3. **Cartesian Augmented-Lagrangian iLQR (ALTRO / CILQR) Back-End with Integrated Riccati Feedback:** Optimizes the top $K$ homotopy seeds directly in **ego-local Cartesian coordinates** $(x, y, \theta, v, \delta)$ over a 3.5–4.0 s horizon ($N = 35\text{–}40$, $\Delta t = 0.1\text{ s}$). Operating in Cartesian space eliminates Frenet curvature singularities on tight 90° downtown corners, off-road areas, and reverse maneuvers. Because iLQR computes time-varying linear-quadratic feedback gains $K_k$ as a byproduct of its backward pass, **trajectory optimization and feedback tracking unify into a single closed-loop law**, $u(t) = u^*(\tau) - K(\tau)(x - x^*(\tau))$, mapped into GTA SA's `CVehicle` pedals/steering via a calibrated inverse actuation model and a deterministic safety filter.

On a single 32-bit x86 CPU core with fixed-size stack/arena matrices, optimizing 2–3 seeds with $n=5$ states and $m=2$ controls requires only $2 \times 2$ matrix inversions per knot point—fitting comfortably inside a **1.5–3.0 ms** planning budget at 10–20 Hz, with the inner feedback/actuation loop running in **< 0.1 ms** at GTA's 50 Hz physics rate.

---

## 1. Literature Review

This review covers established non-ML motion planning, trajectory optimization, and vehicle control literature, alongside reference open-source C++ implementations.

### 1.1 Foundational Surveys & Architectural Taxonomies
- **Paden, B., Čáp, M., Yong, S. Z., Yershov, D., & Frazzoli, E. (2016).** *"A Survey of Motion Planning and Control Techniques for Self-Driving Urban Vehicles."* IEEE Transactions on Intelligent Vehicles, 1(1), 33–55.
  - Canonical taxonomy separating route planning, behavioral decision-making, local motion planning, and feedback control; analyzes differential constraints, computational complexity, and completeness across variational, graph-search, and incremental sampling methods.
- **González, D., Pérez, J., Milanés, V., & Nashashibi, F. (2016).** *"A Review of Motion Planning Techniques for Automated Vehicles."* IEEE Transactions on Intelligent Transportation Systems, 17(4), 1135–1145.
  - Detailed comparison of interpolating curve planners (clothoids, polynomials, Bézier, splines) against graph search and numerical optimization.
- **Katrakazas, C., Quddus, M., Chen, W.-H., & Deka, L. (2015).** *"Real-time motion planning methods for autonomous on-road driving: State-of-the-art and future research directions."* Transportation Research Part C, 60, 416–442.

### 1.2 Graph Search, State Lattices & Hybrid A\*
- **Dubins, L. E. (1957)** (*American Journal of Mathematics*) & **Reeds, J. A., & Shepp, L. A. (1990)** (*Pacific Journal of Mathematics*).
  - Analytical minimum-length curvature-bounded curves for forward-only (Dubins) and forward/reverse (Reeds-Shepp) vehicles. Used as exact steering functions and analytic expansions in Hybrid A\*.
- **Pivtoraiko, M., Knepper, R. A., & Kelly, A. (2009).** *"Differentially Constrained Mobile Robot Motion Planning in State Lattices."* Journal of Field Robotics, 26(3), 308–333.
  - Formalizes state lattices: regular spatial discretizations connected by precomputed or analytically solved boundary-value motion primitives respecting non-holonomic differential constraints.
- **Howard, T. M., & Kelly, A. (2007).** *"Optimal Rough Terrain Trajectory Generation for Wheeled Mobile Robots."* IJRR, 26(2), 141–166.
  - Numerical boundary-value problem (BVP) solver generating curvature-polynomial trajectories over non-planar terrain.
- **Ferguson, D., Howard, T. M., & Likhachev, M. (2008).** *"Motion Planning in Urban Environments."* Journal of Field Robotics, 25(11–12), 939–960 (CMU *Boss*, DARPA Urban Challenge winner).
  - Combines road-aligned trajectory rollouts for structured streets with anytime lattice search (`AD*`) for unstructured zones/parking lots.
- **Dolgov, D., Thrun, S., Montemerlo, M., & Diebel, J. (2010).** *"Path Planning for Autonomous Vehicles in Unknown Semi-structured Environments."* IJRR, 29(5), 485–501 (Stanford *Junior*).
  - Introduces **Hybrid A\***: continuous $(x, y, \theta)$ states anchored in discrete grid cells, dual admissible heuristics (non-holonomic-without-obstacles + 2D holonomic-with-obstacles), periodic Reeds-Shepp analytic shots, and a conjugate-gradient conjugate-path smoother.
- **Ziegler, J., & Stiller, C. (2009).** *"Spatiotemporal State Lattices for Fast Trajectory Planning in Dynamic On-Road Driving Scenarios."* IEEE/RSJ IROS, 2009.
  - Extends conformal road-aligned lattices to $(s, d, t, v)$ using quintic polynomials, running under 20 ms on 2009 CPUs.
- **McNaughton, M., Urmson, C., Dolan, J. M., & Lee, J.-W. (2011).** *"Motion Planning for Autonomous Driving with a Conformal Spatiotemporal Lattice."* IEEE ICRA, 2011.
  - Demonstrates dynamic programming over a road-conformal spatiotemporal lattice allowing arbitrary acceleration profiles for merging, car-following, and overtaking in one unified search.

### 1.3 Frenet-Frame & Decoupled Path/Speed Planning
- **Werling, M., Ziegler, J., Kammel, S., & Thrun, S. (2010 / 2012).** *"Optimal Trajectory Generation for Dynamic Street Scenarios in a Frenet Frame."* IEEE ICRA 2010; expanded in IJRR, 31(3), 346–359 (2012).
  - Decouples longitudinal $s(t)$ (quartic/quintic jerk-optimal polynomials) and lateral $d(t)$ (quintic jerk-optimal polynomials) in road-aligned Frenet coordinates. Handles low-speed singularity by reparameterizing $d(s)$ vs. $d(t)$.
- **Fan, H., Zhu, F., Liu, C., Zhang, L., Zhuang, L., Li, D., Zhu, W., Hu, J., Li, H., & Kong, Q. (2018).** *"Baidu Apollo EM Motion Planner."* arXiv:1807.08048.
  - Industrial Level-4 architecture alternating Path optimization (DP + Spline QP) and Speed optimization (DP + Spline QP) in Frenet space across candidate lanes (an Expectation-Maximization-like alternation).
- **Zhou, J., He, R., Wang, Y., Jiang, S., Zhu, Z., Hu, J., Miao, J., & Luo, Q. (2020).** *"DL-IAPS and PJSO: A Path/Speed Decoupled Trajectory Optimization and its Application in Autonomous Driving."* arXiv:2009.11135.
  - Introduces **Piecewise-Jerk Path/Speed Optimization (PJPO/PJSO)**—solving convex QPs via OSQP for jerk-minimized paths and $s(t)$ speed profiles—and Dual-Loop Iterative Anchoring Path Smoothing for unstructured free space.
- **Ding, W., Zhang, L., Chen, J., & Shen, S. (2019).** *"Safe Trajectory Generation for Complex Urban Environments Using Spatio-Temporal Semantic Corridor."* IEEE RA-L, 4(3), 2997–3004.
  - Extracts connected convex 3D $(s, d, t)$ free-space cubes ("Spatio-Temporal Semantic Corridor", SSC) around predicted traffic and solves a single convex piecewise-Bézier QP with guaranteed safety inside the corridor.

### 1.4 Continuous Trajectory Optimization, Optimal Control & MPC
- **Ziegler, J., Bender, P., Dang, T., & Stiller, C. (2014).** *"Trajectory Planning for Bertha — A Local, Continuous Method."* IEEE IV Symposium, 2014.
  - Real-world 103 km urban/rural autonomous drive using continuous nonlinear trajectory optimization inside dynamic driving corridors, representing vehicle geometry as overlapping discs.
- **Ziegler, J., & Stiller, C. (2010).** *"Fast Collision Checking for Intelligent Vehicle Motion Planning."* IEEE IV Symposium, 2010.
  - Proves exact conservative bounding of rectangular vehicle footprints with $K$ circles (typically 3–4 discs), turning polygon-polygon checks into $O(1)$ ESDF lookups or circle-circle/circle-ellipse checks with smooth analytic gradients.
- **Rösmann, C., Hoffmann, F., & Bertram, T. (2017).** *"Integrated Online Trajectory Planning and Optimization in Distinctive Topologies."* Robotics and Autonomous Systems, 88, 142–153 (TEB Local Planner).
  - Maintains and optimizes multiple trajectories simultaneously across distinct homotopy/homology classes (using complex H-signatures) via sparse graph optimization (`g2o`), directly addressing local minima and switching hysteresis.
- **Chen, J., Zhan, W., & Tomizuka, M. (2019).** *"Autonomous Driving Motion Planning with Constrained Iterative LQR."* IEEE Transactions on Intelligent Vehicles, 4(2), 244–254 (CILQR).
  - Extends iLQR with barrier/exponential constraint shaping for dynamic elliptical obstacles, road boundaries, and control limits in real time (< 5–10 ms), handling coupled spatiotemporal maneuvers in Cartesian space.
- **Howell, T. A., Jackson, B. E., & Manchester, Z. (2019).** *"ALTRO: A Fast Solver for Constrained Trajectory Optimization."* IEEE/RSJ IROS, 2019.
  - Combines an iLQR inner loop with an **Augmented Lagrangian** outer loop (plus optional active-set projection polishing) for fast, numerically well-conditioned handling of general nonlinear state/control inequality constraints.
- **Falcone, P., Borrelli, F., Asgari, J., Tseng, H. E., & Hrovat, D. (2007).** *"Predictive Active Steering Control for Autonomous Vehicle Systems."* IEEE Transactions on Control Systems Technology, 15(3), 566–580.
  - Foundational LTV-MPC and NMPC formulation for vehicle lateral stability and tracking near friction limits.
- **Kong, J., Pfeiffer, M., Schildbach, G., & Borrelli, F. (2015).** *"Kinematic and Dynamic Vehicle Models for Autonomous Driving Control Design."* IEEE IV Symposium, 2015.
  - Empirically demonstrates that a properly discretized kinematic bicycle model matches dynamic bicycle accuracy across typical urban speeds while avoiding low-speed tire-slip singularities ($1/v_x \to \infty$ as $v_x \to 0$).
- **Rajamani, R. (2012).** *Vehicle Dynamics and Control* (2nd ed.). Springer.
  - Standard reference for kinematic/dynamic bicycle models, understeer gradients, tire slip, and lateral/longitudinal control.

### 1.5 Reactive, Sampling-Based & Stochastic Optimal Control
- **Fox, D., Burgard, W., & Thrun, S. (1997).** *"The Dynamic Window Approach to Collision Avoidance."* IEEE Robotics & Automation Magazine, 4(1), 23–33.
  - Velocity-space reactive avoidance over reachable $(v, \omega)$ pairs within a single acceleration window.
- **Karaman, S., & Frazzoli, E. (2011)** (*"Sampling-based Algorithms for Optimal Motion Planning"*, IJRR — RRT\*, PRM\*); **Gammell, J. D., Srinivasa, S. S., & Barfoot, T. D. (2015)** (*BIT\**, ICRA); **Li, Y., Littlefield, Z., & Bekris, K. E. (2016)** (*SST*, IJRR — asymptotically optimal kinodynamic sampling without requiring an exact BVP solver).
- **Williams, G., Drews, P., Goldfain, B., Rehg, J. M., & Theodorou, E. A. (2018).** *"Information-Theoretic Model Predictive Control: Theory and Applications to Autonomous Driving."* IEEE Transactions on Robotics, 34(6), 1603–1622 (MPPI).
  - Derivative-free stochastic optimal control using KL-divergence minimization over thousands of forward dynamics rollouts weighted by Boltzmann softmax. Excels on GPU for aggressive high-slip racing; noisy and sample-hungry on single-core CPUs.

### 1.6 Safety, Uncertainty & Interactive Multi-Agent Foundations
- **Fraichard, T., & Asama, H. (2004).** *"Inevitable Collision States — A Step Towards Safer Robots?"* Advanced Robotics, 18(10), 1001–1024.
  - Formalizes **Inevitable Collision States (ICS)** and establishes braking-to-stop feasibility as a necessary condition for persistent safety.
- **Hardy, J., & Campbell, M. (2013).** *"Contingency Planning Over Probabilistic Obstacle Predictions for Autonomous Road Vehicles."* IEEE Transactions on Robotics, 29(4), 913–929.
  - Optimizes a shared short-term trajectory prefix branching into multiple contingency plans for distinct obstacle intent hypotheses, preventing both collisions and overly conservative "freezing."
- **Trautman, P., & Krause, A. (2010).** *"Unfreezing the Robot: Navigation in Dense, Interacting Crowds."* IEEE/RSJ IROS, 2010.
  - Identifies the **freezing robot problem** when uncertainty tubes grow unboundedly under non-interactive predictions.
- **Althoff, M., Koschi, M., & Manzinger, S. (2017).** *"CommonRoad: Composable Benchmarks for Motion Planning on Roads."* IEEE IV Symposium, 2017.
  - Standard benchmark suite and formal problem specification for evaluating non-ML planners across urban and highway scenarios.

### 1.7 Reference Open-Source Implementations & Solvers
| Project / Library | Language & License | Core Algorithms | Relevance to GTA SA (32-bit C++ CPU) |
|---|---|---|---|
| **Baidu Apollo** (`modules/planning`) | C++, Apache 2.0 | Frenet DP + Piecewise-Jerk QP (OSQP) + Hybrid A\* (OpenSpace) | Gold-standard reference for road-corridor DP, ST-graphs, and OpenSpace Hybrid A\*. |
| **Autoware Universe** | C++, Apache 2.0 | Behavior path/velocity planner, Frenet/MPC lateral tracker, Freespace A\*/Hybrid A\* | Modular ROS 2 stack; strong reference for drivable-area boundaries and MPC tracking. |
| **ALTRO-C++** (`altro-cpp`) | C++17, MIT | Augmented-Lagrangian iLQR with fixed-size Eigen math | Direct algorithmic blueprint for a sub-millisecond, zero-allocation Cartesian CILQR/ALTRO back-end. |
| **OSQP** (Stellato et al., 2020) | C (no deps), Apache 2.0 | ADMM sparse convex QP solver with warm-starting | Best lightweight C solver if adding convex QP path/speed smoothing; compiles cleanly on 32-bit MinGW. |
| **acados** (Verschueren et al., 2022) | C + BLASFEO, BSD-2 | Real-time SQP/RTI NMPC with HPIPM | Very fast embedded NMPC, though BLASFEO x86-32 tuning and codegen add build complexity vs. custom ALTRO. |
| **teb_local_planner** (Rösmann) | C++, BSD | Homotopy-class exploration + sparse graph optimization | Reference for H-signature homotopy deduplication and hysteresis switching. |
| **Nav2 Smac Planner** (Hybrid-A\*) | C++, Apache 2.0 | Analytic-expansion Hybrid A\* with precomputed Reeds-Shepp LUT | Clean modern C++ Hybrid A\* reference with traversal tables and costmap lookups. |
| **CommonRoad / SPOT** | C++/Python, BSD | Formal reachability sets and urban planning benchmarks | Reference for benchmark metrics, vehicle models, and set-based obstacle inflation. |

---

## 2. Comparative Analysis of Approaches

### 2.1 Comparison Matrix

Computational costs are estimated for a **single 32-bit x86 CPU core** (no GPU, C++20 `-O2 -msse2`), 4 s planning horizon, ~20–40 nearby dynamic agents, and a $60\text{ m} \times 60\text{ m}$ local static scene.

| Approach | Continuous Dynamics & Constraints | Joint Space–Time | Static & Dynamic Obstacles | Obstacle Uncertainty | Hard vs. Soft Constraints | Replanning Stability | Local Minima & Deadlocks | Est. 32-bit CPU Cost | Overall Suitability for GTA SA |
|---|---|---|---|---|---|---|---|---|---|
| **Hybrid A\*** (Dolgov 2010) | Good for kinematics ($\kappa_{\max}$, reverse); ignores accel/jerk/friction | Poor natively (4D $(x,y,\theta,t)$ explodes state space) | Excellent for static & narrow gaps; poor for fast moving traffic | Hard to embed without exploding branching factor | Hard binary collision; soft traversal costs | Moderate (grid aliasing can flip discrete paths) | **Excellent** (global search; natively finds multi-point reverse turns) | 2–15 ms (depends on grid & horizon) | **High as fallback/recovery front-end**; unsuitable alone for dynamic traffic |
| **Spatial State Lattice** (Pivtoraiko 2009; current `local_paths.cpp`) | Good curvature/G2; ignores speed/accel dynamics | **None** (spatial only) | Static ok; dynamic obstacles frozen at $t=0$ | None | Hard clearance filter on edges | Moderate (discrete jumps between layers) | Good within corridor; fails when blocked/off-road | 0.2–1.0 ms | **Insufficient alone**; strong basis for spatiotemporal extension |
| **Spatiotemporal State Lattice / DP** (Ziegler 2009; McNaughton 2011) | Moderate (discrete speed/accel primitives; curvature approximate) | **Native** in $(s, d, t, v)$ | Good for on-road static & moving traffic | Easy via time-indexed occupancy cost | Hard occupancy pruning + soft cost | Moderate (discretization quantization causes jitter unless smoothed) | Good for lane/gap topology; fails off-road or reverse | 0.5–2.5 ms (coarse grid) | **Excellent on-road front-end** to discover distinct homotopy classes |
| **Frenet Polynomial Sampling** (Werling 2010/2012) | Smooth jerk-optimal $s(t), d(t)$; kinematic/friction checked *post-hoc* | Decoupled $d(t) \times s(t)$ grid | Good on highways / gentle curves | Easy via inflated tubes during collision check | Post-hoc feasibility rejection (no constraint projection) | Good with hysteresis cost | Prone to empty feasible set in tight spaces; **Frenet singularity** on sharp turns & $v \approx 0$ | 0.5–2.0 ms (100–300 pairs) | **Moderate**; breaks down in GTA's sharp 90° junctions, alleys, and reverse |
| **Sampling-Based (RRT\* / BIT\* / SST)** | Exact forward dynamics (SST) or needs BVP solver (RRT\*) | Possible but high-dimensional ($x,y,\theta,v,t$) | General, handles narrow gaps asymptotically | Can check stochastic occupancy | Hard rejection; poor soft-objective convergence | **Poor** (stochastic trees vary frame-to-frame; breaks determinism unless seeded & even then noisy) | Globally probabilistically complete | 10–100+ ms for smooth urban trajectories | **Low** for real-time 10–20 Hz urban driving; too slow and jittery |
| **Dynamic Window Approach (DWA)** (Fox 1997) | Good 1-step acceleration window; constant-curvature arc assumption | **Poor** (myopic 1-step constant $(v,\omega)$ arcs) | Reactive static avoidance; weak on overtaking/crossing | Poor (no multi-step foresight) | Hard braking-distance filter + soft score | Moderate (can oscillate near obstacles) | **Severe local minima** (trapped behind slow cars or U-shaped blocks) | 0.1–0.5 ms | **Low as planner**; useful concept only for a last-line reactive safety filter |
| **Direct NMPC / SQP** (Falcone 2007; acados) | **Excellent** (exact nonlinear bicycle + friction ellipse + actuators) | **Native** | Smooth constraints via signed distance / ellipses | Covariance tubes / chance constraints | **Native** hard inequalities + soft slacks | **Excellent** (warm-started receding horizon) | **Trapped in initial homotopy class**; cannot discover reverse maneuvers | 2–10 ms (with sparse QP solver) | **High** for local optimization/tracking, requires topological front-end |
| **MPPI / Stochastic Optimal Control** (Williams 2018) | **Excellent** (arbitrary black-box dynamics, even non-smooth) | **Native** | Arbitrary non-smooth obstacle penalties | Natural Monte Carlo noise injection | Soft penalties only (hard constraints approximated by huge costs) | **Noisy** at low sample counts; requires GPU for low variance | Can jump small local minima; still fails deep deadlocks / reverse | 15–80 ms on single CPU for 1000+ rollouts (needs GPU) | **Low on 32-bit CPU**; poor determinism/sample efficiency without GPU |
| **Trajectory Optimization (CILQR / ALTRO)** (Chen 2019; Howell 2019) | **Excellent** (exact nonlinear dynamics, steering rate, friction circle) | **Native** in Cartesian $(x,y,\theta,v,\delta,t)$ | Smooth ESDF + time-indexed ellipses/capsules | Analytical time-growing ellipses & terminal brake-safety | **Strong** via Augmented Lagrangian + slack variables | **Excellent** (warm-start + free Riccati feedback $K_k$) | **Local optimizer** (stays in seed homotopy class); solved via multi-seed front-end | **0.4–0.8 ms per seed** (1.5 ms for 3 seeds) | **Optimal back-end** for 32-bit CPU GTA SA |
| **Decoupled DP + Piecewise-Jerk QP (Apollo EM)** (Fan 2018; Zhou 2020) | Approximate in Frenet; curvature linearized; speed exact in $s$-$t$ | Alternating (EM) path $\leftrightarrow$ speed | Very strong on structured roads | Inflated ST-polygons & lateral bounds | Hard linear box constraints + soft slacks (convex QP) | **Excellent** (convex QP has unique global optimum per homotopy) | Needs separate Hybrid A\* for unstructured / reverse; **Frenet breaks on tight turns** | 1.0–3.0 ms (OSQP) | **Strong runner-up**; weaker than Cartesian ALTRO on GTA's sharp junctions & off-road |
| **Hybrid Global/Local (SpT Lattice + Hybrid A\* + Cartesian ALTRO)** | **Excellent** | **Native** | **Unified static ESDF + dynamic tubes** | Multi-modal tubes + terminal ICS safety | Hard AL constraints + soft continuous objectives | **Excellent** (warm-start seed + hysteresis + Riccati feedback) | **Global topology + reverse recovery + smooth local optimum** | **1.5–3.5 ms typical** (up to 6–8 ms on rare Hybrid A\* recovery) | **Recommended Architecture** |

### 2.2 Evaluation Against the Eight Core Problem Axes

1. **Continuous vehicle dynamics & physical constraints:** Purely geometric planners (quintic splines, Hybrid A\*, spatial lattices) treat a car as a curvature-bounded curve, ignoring steering-rate lag, acceleration/braking limits, road grade, and the longitudinal–lateral tire friction ellipse ($a_x^2 + a_y^2 \le a_{\max}^2$). Only optimal-control methods (ALTRO/CILQR, NMPC, MPPI) enforce all dynamic constraints natively during optimization.
2. **Joint spatial and temporal planning:** Decoupled path-then-speed planning fails when timing determines geometry (e.g., passing a stopped car before an oncoming vehicle arrives, or slipping across a downtown junction between two cross-traffic cars). Joint $(x, y, \theta, v, \delta)$ optimization over time $t_0 \dots t_N$ resolves "go left now", "slow and go left", and "yield behind" within a single mathematical objective.
3. **Static & dynamic obstacle avoidance:** Separating static collision geometry into a fast **2D elevation-filtered ESDF** ($O(1)$ bilinear distance & gradient lookup) while keeping dynamic agents as analytic **time-indexed inflated capsules/ellipses** avoids rasterizing moving cars into expensive 3D grids while giving smooth gradients everywhere.
4. **Uncertainty in obstacle motion:** GTA SA vehicles follow `ThePaths` links roughly, brake abruptly, and turn at junctions without signaling; pedestrians wander off sidewalks. Deterministic point-prediction causes collisions (as seen when the team's 2–3 s crossing-time trial dropped Downtown success from 2/5 to 1/5). Bounded **uncertainty growth** (linear/sqrt inflation over horizon, capped to prevent the freezing-robot problem) combined with **road-exit multi-modal prediction** and **braking-safety terminal constraints** handles uncertainty deterministically without ML.
5. **Hard constraints vs. soft objectives:** Pure hard constraints (e.g., strict 0.5 m static clearance) cause solver infeasibility in GTA SA's narrow alleys or dense queues; pure soft penalties (MPPI/potential fields) allow the car to clip corners to save 0.2 s. **Augmented Lagrangian optimization with bounded slack variables** (exact penalty / ALTRO) gives strict compliance whenever feasible and graceful minimum-violation degradation when a gap is genuinely tight.
6. **Temporal consistency & replanning stability:** Oscillation ("pass left $\leftrightarrow$ follow") occurs when two homotopy classes have nearly equal instantaneous cost. Solving stability mathematically—rather than via ad-hoc hold timers—requires (a) **always including the time-shifted previous trajectory as a candidate warm-start seed**, and (b) adding a smooth **quadratic trajectory-continuity penalty** $\lambda_{\text{prev}} \sum_k \|p_k - p^{\text{prev}}_{k+1}\|^2$ (or homotopy-switch surcharge $\Delta J_{\text{switch}}$) directly into the objective function.
7. **Local minima, infeasible solutions & deadlocks:** No single continuous optimizer can escape a dead end or switch from "pass left" to "pass right" across a truck. Maintaining $K$ topologically distinct seeds (Rösmann et al., 2017) solves pass-left vs. pass-right vs. follow; invoking **Bidirectional Hybrid A\*** automatically when forward seeds make insufficient progress solves deadlocks and blocked streets without hand-coded recovery phases.
8. **Computational complexity & real-time performance:** On 32-bit Windows CPU, general interior-point NLP solvers (IPOPT) and GPU-style MPPI are too slow. Exploiting the **Markov chain / Riccati block-tridiagonal structure** of optimal control reduces complexity from $O(N^3(n+m)^3)$ to $O(N(n^3 + m^3))$—linear in horizon $N$. For $n=5, m=2, N=40$, one iLQR iteration performs only ~15,000 FLOPs (~50–100 $\mu$s on x86 SSE2).

---

## 3. Challenging Existing Assumptions & Recommended Architecture

### 3.1 Challenging Key Assumptions in the Current Pipeline

Before committing to an architecture, four implicit assumptions in the current codebase deserve direct challenge:

1. **Assumption 1: "Path generation, path evaluation, and vehicle control should be separate sequential stages."**
   - *Critique:* In `path_generation.h`, `GeneratePaths` / `GenerateLocalPaths` emit purely spatial `CandidatePath` curves without velocities, timestamps, or dynamic predictions, intending for a downstream scorer to pick one and a Pure Pursuit controller to track it. This forces a brittle cascade:
     - The generator cannot know whether a lateral shift is dynamically reachable at current speed without violating steering-rate or friction limits.
     - The generator must emit a fake `PathFamily::Stop` without knowing whether braking can actually stop before the obstacle (`local_paths.cpp:165`).
     - Pure Pursuit treats the chosen path as a geometric carrot, introducing phase lag, corner cutting, and throttle-steer spinouts that were invisible to the path scorer.
   - *Resolution:* **Unify trajectory shaping, speed profiling, and feedback control into a single receding-horizon optimal control back-end (Cartesian ALTRO/CILQR).** Separate only the *non-convex discrete topology search* (front-end) from the *continuous trajectory optimization + Riccati feedback* (back-end), followed by a thin *inverse GTA actuation mapper*.

2. **Assumption 2: "A Frenet-frame coordinate system along the GPS polyline is the right space for trajectory optimization."**
   - *Critique:* Frenet planning (Werling 2010; Apollo EM) shines on smoothly curved highways with clean HD maps. GTA San Andreas has **piecewise-linear `ThePaths` links with sharp 90° junction corners**, missing road widths, sudden GPS trims/revisions, steep ramps, and off-road recovery scenarios. Whenever road curvature $\kappa_r$ is large (a tight corner with radius $R = 6\text{ m}$), the Frenet Jacobian determinant $1 - \kappa_r d$ approaches zero or goes negative for lateral offsets $d \approx 4\text{–}6\text{ m}$, causing mathematical singularities and wildly distorted trajectories. Moreover, Frenet planning cannot represent reversing ($v < 0$) or cleared-GPS free space.
   - *Resolution:* Use **road-corridor / Frenet coordinates ONLY in the coarse on-road front-end and as soft reference costs** (progress along the smoothed GPS centerline, lane preference). Perform **all continuous optimization and collision checking in ego-local Cartesian coordinates** $(x, y, \theta, v, \delta)$.

3. **Assumption 3: "Stuck recovery needs a dedicated heuristic state machine (Reverse $\to$ ForwardSwing $\to$ EmergencyReposition)."**
   - *Critique:* The existing `RecoveryStage` machine guesses a reverse steering sign, backs up blindly for fixed durations, and swings forward—often wedging itself deeper into tight downtown corners.
   - *Resolution:* Reversing is simply **motion planning with $v \in [-v_{\text{rev}}, v_{\max}]$**. When all forward homotopy seeds fail feasibility or yield near-zero net progress along the goal for a short horizon, the planner invokes **Bidirectional Hybrid A\*** over the local ESDF to produce a kinematically feasible forward/reverse path (split at zero-velocity cusps) and hands the active segment to the exact same ALTRO/CILQR optimizer. Emergency reposition remains solely as an external physics-fault escape hatch (e.g., car flipped upside down on its roof or clipped inside map geometry), never a driving tactic.

4. **Assumption 4: "7 raycast whiskers are an adequate static obstacle representation."**
   - *Critique:* Sparse raycasts miss thin poles, curbs, and corners between rays, and provide no smooth spatial gradient—producing jerky `steerBiasRad` repulsion. Meanwhile, the codebase *already* extracts detailed `WorldObject::solids` (`SolidPart` OBBs from GTA's COL2/3 models in [ride_assets.py](../tools/gameplay_tests/ride_assets.py)).
   - *Resolution:* Rasterize nearby elevation-filtered `SolidPart` boxes into a **local 2D occupancy grid + exact linear-time Euclidean Signed Distance Field (ESDF)** (Felzenszwalb & Huttenlocher, 2012) at 0.25–0.35 m resolution. Keep the 7 live raycasts solely as **supplemental point obstacles** stamped into the grid (covering any unstreamed static map geometry missing from `FindObjectsInRange`).

### 3.2 Recommended Architecture Overview

```mermaid
flowchart TD
    WS["WorldSnapshot (immutable)"] --> ENV["1. Local Scene & Elevation Filter"]
    GOAL["MissionGoal & Config"] --> ENV
    PREV["Previous PlannerState"] --> FE

    ENV --> ESDF["2.5D-Filtered Local ESDF (60x60m, 0.25m)"]
    ENV --> REF["Smoothed C2 Reference Spine & Corridor"]
    ENV --> PRED["Multi-Modal Dynamic Predictor (t = 0..4s)"]

    ESDF --> FE["2. Multi-Homotopy Front-End"]
    REF --> FE
    PRED --> FE

    FE -->|"Seed 0: Time-shifted prev plan"| BE["3. Cartesian ALTRO / CILQR Optimizer"]
    FE -->|"Seeds 1..2: SpT Corridor Lattice / DP"| BE
    FE -->|"Fallback (if blocked): Bidir Hybrid A*"| BE

    ESDF --> BE
    REF --> BE
    PRED --> BE

    BE -->|"Optimal (x*, u*, K*) + Minimum Cost Selection"| CTRL["4. Closed-Loop Riccati Control + Safety Filter"]
    BE -->|"Updated PlannerState"| PREV

    CTRL --> INV["5. Calibrated GTA SA Inverse Actuation Map"]
    INV --> ACT["ControlOverride (steer, gas, brake, handbrake)"]
```

### 3.3 Why This Architecture Over the Runner-Up (Baidu Apollo EM: Frenet DP + Piecewise-Jerk QP)

The closest credible alternative is an **Apollo-style Frenet EM Planner** (Frenet Path DP $\to$ Piecewise-Jerk Path QP $\to$ ST Speed DP $\to$ Piecewise-Jerk Speed QP via OSQP, plus a separate OpenSpace Hybrid A\* + Cartesian optimizer and a separate MPC tracker).

We recommend **Homotopy-Guided Cartesian ALTRO/CILQR** over Apollo EM for GTA San Andreas for four decisive reasons:
1. **Single continuous optimizer everywhere:** Apollo EM requires maintaining *three* separate optimization formulations (Frenet Path QP, ST Speed QP, and Cartesian OpenSpace smoother) plus a fourth module for tracking MPC. Cartesian ALTRO uses **one** small (~600–900 LOC) solver for straight roads, tight 90° downtown corners, uphill ramps, overtaking, off-road bypasses, and reverse-gear segments—and outputs the feedback tracker $K_k$ directly.
2. **True joint space-time coupling:** In GTA's chaotic traffic (no lane discipline during evasive maneuvers, sudden cross-traffic, aggressive Hurry speeds up to 38 m/s), speed and lateral trajectory are tightly coupled. Cartesian ALTRO optimizes acceleration and steering rate *simultaneously* against moving elliptical obstacles and the friction circle.
3. **No Frenet curvature singularities or map-quality fragility:** GTA SA has coarse polygonal GPS nodes, missing road widths, and sharp intersections where Frenet projections fold onto themselves. In Cartesian ALTRO, the GPS reference is merely a smooth cost term—if the car leaves the road or GPS temporarily clears, the math never breaks.
4. **Zero external solver dependencies & predictable 32-bit performance:** Custom fixed-size C++20 ALTRO ($5 \times 5$ and $2 \times 2$ math) requires no third-party sparse matrix library, zero dynamic heap allocation inside the solve loop, and deterministic floating-point execution.

*(Note: If the team later wants an even simpler Phase 1 milestone, the Frenet corridor DP front-end alone with a 1D ST-speed profile can be benchmarked first—see Section 7—before activating the ALTRO back-end.)*

### 3.4 How Desired Behaviors Emerge Naturally (Without Special-Case Rules)

| Desired Behavior | Mathematical Mechanism Producing It | Rules Eliminated |
|---|---|---|
| **Road following & intersections** | Reference tracking cost on smoothed $C^2$ GPS spine + curvature-bounded lateral acceleration constraint $v^2 |\kappa| \le a_{\text{lat,max}}$ naturally slows the car before sharp turns and takes smooth racing/apex lines within corridor bounds. | Menger curvature lookahead hacks; `Decision::Approach / Commit / Clear` state machine. |
| **Overtaking slower vehicles** | Progress/speed-tracking objective rewards maintaining $v_{\text{ref}}$; Spatiotemporal Front-End proposes a pass-left/right homotopy seed; Cartesian ALTRO shifts laterally around the moving vehicle's predicted $(x(t), y(t))$ ellipse whenever the total cost (time saved vs. lateral/opposing-lane penalty) beats following. | `desiredLaneShift` heuristics, side-occupancy flags, hardcoded shift distances. |
| **Following traffic when overtaking is impractical** | When adjacent/opposing lanes contain oncoming predicted ellipses or static walls (high AL collision cost), the pass seeds either become infeasible or incur higher total cost than the follow seed; ALTRO smoothly matches leader speed at safe headway $d_{\text{safe}}(v)$. | `Decision::Queue`, fixed queue timers, separate car-following controller. |
| **Narrow gaps & obstacle avoidance** | Multi-circle ego footprint checked against the 0.25 m ESDF with exact clearance constraint $d_{\text{ESDF}}(p_c) \ge r_c + d_{\min}$ and slack variables. ALTRO centers the vehicle through narrow gaps to maximize clearance margin while slowing down to reduce required turning radius and lateral error. | 7-ray whisker `steerBiasRad` repulsion; ad-hoc clearance thresholds. |
| **Predicting & reacting to moving obstacles** | Time-indexed obstacle trajectories $\mu_j(t)$ with growing uncertainty semi-axes $(a_j(t), b_j(t))$ enter the stage constraints at every step $k=0\dots N$. Crossing traffic and pedestrians naturally cause the optimizer to brake earlier or slip behind/ahead depending on minimal jerk + clearance cost. | Separate `crossing` / `oncoming` / `pedestrian` branching rules in `traffic_plan.cpp`. |
| **Waiting, braking & accelerating smoothly** | Jerk and acceleration regularization ($\|j\|^2, \|a\|^2$), velocity bounds $v \ge 0$ (in forward mode), and dynamic obstacle constraints make smooth deceleration to $v=0$ and smooth acceleration once the obstacle clears optimal automatically. | `hardStop` boolean overrides, ad-hoc arrival deceleration ramps. |
| **Recovering from blocked / deadlocked positions** | Forward seeds return infeasible or progress $\Delta s < \epsilon$; front-end automatically triggers Bidirectional Hybrid A\* on the ESDF, generating a Reeds-Shepp/cusp path with $v < 0$ segment, refined by the same ALTRO solver. | `RecoveryStage::Reversing`, `ForwardSwing`, fixed `-0.72` reverse gas, blind reverse steer signs. |
| **Exploring alternative drivable space** | Front-end samples cross-sections beyond nominal lane guides up to the drivable corridor / ESDF free space, with a graduated soft cost (forward lane $<$ opposing lane $<$ shoulder/off-road). When the road is blocked, the lower progress cost of bypassing outweighs the off-lane penalty. | Hardcoded `roadsideM` special cases; rigid lane-only Pure Pursuit. |
| **Trajectory continuity without oscillation** | Seed 0 (time-shifted previous optimal trajectory) + quadratic continuity penalty $w_{\text{prev}}\|p_k - p^{\text{prev}}_{k+1}\|^2$ + homotopy-switch cost $\Delta J_{\text{switch}}$ enforce mathematical hysteresis: a new maneuver is adopted only when its total horizon benefit exceeds the switching margin. | `laneShiftHoldUntilMs`, `holdUntilMs`, `clearUntilMs` heuristic timers. |

---

## 4. Mathematical Formulation

### 4.1 Coordinate Frames & Conventions

To preserve IEEE-754 precision far from San Andreas's world origin ($\pm 3000\text{ m}$), all planning computations operate in an **ego-local horizontal tangent frame** $\mathcal{F}_L$ anchored at ego's position $p_0 = (X_0, Y_0, Z_0)$ at planning instant $t_0$, with axes aligned to GTA world North/East/Up:
- $+x$: East, $+y$: North, $+z$: Up (matching `world_snapshot.h` world axes, shifted by $-p_0$).
- Heading $\theta \in (-\pi, \pi]$ follows GTA SA's verified convention: $\theta = 0$ points North ($+y$), positive $\theta$ rotates counter-clockwise (left, toward $-x$):
  $$\mathbf{t}(\theta) = \begin{bmatrix} -\sin\theta \\ \cos\theta \end{bmatrix}, \qquad \mathbf{n}_R(\theta) = \begin{bmatrix} \cos\theta \\ \sin\theta \end{bmatrix}$$
- Steering angle $\delta \in [-\delta_{\max}, +\delta_{\max}]$: $+\delta$ steers left, $-\delta$ steers right (matching `CVehicle::m_fSteerAngle` at `+0x494`).
- Elevation $z(x, y)$ and longitudinal road grade $\phi(x, y) = \arcsin(\nabla z \cdot \mathbf{t}(\theta))$ are evaluated on a local 2.5D deck surface interpolated from the matched road spine and terrain queries.

### 4.2 State & Control Vectors

We choose a **5-state, 2-control rear-axle kinematic bicycle model** augmented with steering state (for continuous curvature $G^2$ smoothness and steering-rate limits), or optionally a **6-state** model adding longitudinal acceleration $a$ for $C^2$ jerk continuity:

**Recommended Primary Model ($n = 6, m = 2$ — Jerk & Steer-Rate Controlled):**
$$\mathbf{x} = \begin{bmatrix} x \\ y \\ \theta \\ v \\ a \\ \delta \end{bmatrix} \in \mathbb{R}^6, \qquad \mathbf{u} = \begin{bmatrix} j \\ \omega_\delta \end{bmatrix} \in \mathbb{R}^2$$

where:
- $(x, y)$: rear-axle position in $\mathcal{F}_L$ (m). Relating to vehicle model origin via known `rearAxleYM` $y_r < 0$: $\mathbf{p}_{\text{origin}} = (x, y)^T - y_r \mathbf{t}(\theta)$.
- $\theta$: vehicle yaw heading (rad).
- $v$: signed longitudinal velocity at the rear axle (m/s; $v > 0$ forward, $v < 0$ reverse).
- $a$: longitudinal acceleration (m/s²), enabling smooth jerk control and direct actuator continuity.
- $\delta$: front-wheel steering angle (rad).
- $j = \dot{a}$: longitudinal jerk (m/s³).
- $\omega_\delta = \dot{\delta}$: steering angular rate (rad/s).

*(A minimal 5-state variant $\mathbf{x} = [x, y, \theta, v, \delta]^T$, $\mathbf{u} = [a, \omega_\delta]^T$ can be used in Phase 1 prototyping, penalizing $(a_k - a_{k-1})^2 / \Delta t^2$ for jerk; promoting $a$ into the state makes the cost purely stage-separable for standard iLQR.)*

### 4.3 Continuous & Discrete Vehicle Dynamics

#### Kinematic Bicycle Model (Rear-Axle Reference)
Let $L > 0$ be the vehicle wheelbase (`VehicleProfile::wheelbaseM`, extracted from DFF wheel dummies). In continuous time:
$$\dot{x} = -v \sin\theta, \qquad \dot{y} = v \cos\theta, \qquad \dot{\theta} = \frac{v}{L} \tan\delta$$
$$\dot{v} = a, \qquad \dot{a} = j, \qquad \dot{\delta} = \omega_\delta$$

Notice two critical properties:
1. **Zero low-speed singularity:** Unlike dynamic bicycle tire-slip models (which divide by $v_x$ to compute slip angles $\alpha = \arctan((v_y + l_f r)/v_x) - \delta$), the kinematic model is smooth and exact through $v = 0$ and for **reverse driving ($v < 0$)** without mode switches.
2. **High-speed understeer & grade correction (Kong et al., 2015):** At higher speeds (Hurry mode, $v > 15\text{ m/s}$), real and GTA SA vehicles exhibit tire compliance / understeer and hill gravity effects. Rather than switching to a singular tire model inside the optimizer, we capture both cleanly:
   - **Effective understeer gradient $K_{\text{us}}$** (optional calibrated scalar per vehicle class):
     $$\dot{\theta} = \frac{v}{L (1 + K_{\text{us}} v^2)} \tan\delta$$
     This preserves smoothness at $v = 0$, matches steady-state cornering understeer at high speed, and prevents the planner from commanding unrealistic high-speed turn-ins.
   - **Road grade & aerodynamic drag** are handled inside the **friction/acceleration bounds** and the **inverse actuation map** (Section 4.7): achievable longitudinal acceleration on slope $\phi$ is shifted by $-g \sin\phi - c_d v |v|$.

#### Discretization
With planning horizon $T = 4.0\text{ s}$, time step $\Delta t = 0.1\text{ s}$ ($N = 40$ steps; or variable-step discretization: $20 \times 0.05\text{ s}$ near-term + $20 \times 0.15\text{ s}$ far-term for finer immediate control over the same 4.0 s horizon), integrate $\mathbf{x}_{k+1} = f(\mathbf{x}_k, \mathbf{u}_k)$ using **explicit 4th-order Runge-Kutta (RK4)** (or 2nd-order midpoint RK2, which already gives $< 1\text{ mm}$ error at $\Delta t = 0.1\text{ s}$ and cheaper analytic Jacobians $A_k = \frac{\partial f}{\partial \mathbf{x}}, B_k = \frac{\partial f}{\partial \mathbf{u}}$).

### 4.4 Geometric Vehicle Footprint & Collision Primitives

Following **Ziegler & Stiller (2010)**, approximate the ego vehicle's oriented bounding box (length $\ell$, width $w$, local bounds $[x_{\min}, x_{\max}] \times [y_{\min}, y_{\max}]$) by $M_c = 3$ (or $4$ for long trucks/buses) equally spaced discs of radius $r_c$ along the vehicle's longitudinal centerline:
$$r_c = \sqrt{\left(\frac{w}{2}\right)^2 + \left(\frac{\ell}{2 M_c}\right)^2}, \qquad \mathbf{p}_c^{(i)}(\mathbf{x}) = \begin{bmatrix} x \\ y \end{bmatrix} + s_i \mathbf{t}(\theta) + x_{\text{off}} \mathbf{n}_R(\theta), \quad i = 1 \dots M_c$$
where $s_i$ are the fixed longitudinal offsets from the rear axle to each disc center and $x_{\text{off}} = \frac{1}{2}(x_{\min} + x_{\max})$ accounts for any model origin asymmetry. Every collision constraint then becomes a smooth differentiable function of $\mathbf{p}_c^{(i)}(\mathbf{x})$ alone.

### 4.5 Constraints (Hard vs. Soft Formulation)

Let $\mathcal{C}(\mathbf{x}_k, \mathbf{u}_k) \le \mathbf{0}$ denote inequality constraints enforced via Augmented Lagrangian multipliers inside ALTRO.

#### 1. Kinematic & Actuation Box Constraints (Hard)
$$|\delta_k| \le \delta_{\max}, \qquad |\omega_{\delta,k}| \le \omega_{\delta,\max}$$
$$v_{\min} \le v_k \le v_{\max}, \qquad a_{\min}(\phi_k) \le a_k \le a_{\max}(v_k, \phi_k), \qquad |j_k| \le j_{\max}$$
where in forward mode $v_{\min} = 0$, and in a reverse Hybrid A\* segment $v_{\max} = 0, v_{\min} = -v_{\text{rev,max}}$.

#### 2. Combined Tire Friction Ellipse (Hard)
Lateral acceleration is $a_{\text{lat}}(\mathbf{x}_k) = v_k \dot{\theta}_k = \frac{v_k^2 \tan\delta_k}{L (1 + K_{\text{us}} v_k^2)}$. Enforcing the Kamm friction circle prevents throttle+steer RWD spinouts and cornering skids natively:
$$g_{\text{fric}}(\mathbf{x}_k) = \left(\frac{a_k}{a_{\text{long,lim}}}\right)^2 + \left(\frac{a_{\text{lat}}(\mathbf{x}_k)}{a_{\text{lat,max}}}\right)^2 - 1 \le 0$$
*(For motorcycles/quads, $a_{\text{lat,max}}$ and $\delta_{\max}$ reflect bike handling limits automatically from `VehicleProfile`.)*

#### 3. Static Obstacle Avoidance via 2.5D-Filtered ESDF (Hard + Bounded Slack)
From all nearby `WorldObject::solids` whose vertical span $[z_{\text{bot}}, z_{\text{top}}]$ overlaps the road deck band $[z_{\text{deck}} + 0.25\text{ m}, z_{\text{deck}} + h_{\text{ego}} + 0.5\text{ m}]$ (plus any live raycast hit points), compute a local 2D signed distance field $d_{\text{ESDF}}(\mathbf{p})$ with bilinear interpolation and finite-difference gradient $\nabla d_{\text{ESDF}}(\mathbf{p})$. For each ego disc $i \in \{1 \dots M_c\}$:
$$g_{\text{stat}}^{(i)}(\mathbf{x}_k) = (r_c + d_{\text{stat,safe}}) - d_{\text{ESDF}}(\mathbf{p}_c^{(i)}(\mathbf{x}_k)) \le 0$$
To prevent hard infeasibility in ultra-tight GTA alleys, split the margin into a **hard physical clearance** $d_{\text{hard}} \approx 0.15\text{ m}$ (high AL penalty) and a **soft comfort buffer** $d_{\text{buf}} \approx 0.60\text{ m}$ (smooth quadratic hinge penalty in the objective).

#### 4. Dynamic Obstacle Avoidance with Time-Growing Uncertainty (Hard + Soft Buffer)
Each dynamic agent $j$ (vehicle or pedestrian) is predicted over $k = 0 \dots N$ by one or more motion modes $m \in \mathcal{M}_j$ (e.g., road-link continuation vs. constant-velocity/constant-turn-rate; braking/constant-speed for lead cars). Each predicted pose $(\boldsymbol{\mu}_{j,m,k}, \psi_{j,m,k})$ is bounded by an oriented ellipse (or capsule) whose semi-axes grow with prediction time $t_k = k \Delta t$ and agent uncertainty:
$$a_{j,k} = \frac{\ell_j}{2} + r_c + d_{\text{dyn}} + \sigma_{\parallel,j}(t_k), \qquad b_{j,k} = \frac{w_j}{2} + r_c + d_{\text{dyn}} + \sigma_{\perp,j}(t_k)$$
with **bounded uncertainty growth** (preventing the freezing-robot problem):
$$\sigma_{\parallel,j}(t) = \min(\sigma_{\parallel,\max}, \; c_{\parallel} t + \tfrac{1}{2} \tilde{a}_j t^2), \qquad \sigma_{\perp,j}(t) = \min(\sigma_{\perp,\max}, \; c_{\perp} \sqrt{t})$$
Rotating the relative vector $\Delta \mathbf{p} = \mathbf{p}_c^{(i)}(\mathbf{x}_k) - \boldsymbol{\mu}_{j,m,k}$ into obstacle $j$'s frame via $R(\psi_{j,m,k})^T$:
$$g_{\text{dyn}}^{(i,j,m)}(\mathbf{x}_k) = 1 - \Delta\mathbf{p}^T R(\psi_{j,m,k}) \begin{bmatrix} b_{j,k}^{-2} & 0 \\ 0 & a_{j,k}^{-2} \end{bmatrix} R(\psi_{j,m,k})^T \Delta\mathbf{p} \le 0$$
- **Pedestrians** use isotropic circles with larger $d_{\text{dyn}}$ and higher lateral growth $c_\perp$ (reflecting holonomic sudden stepping).
- **Oncoming / high-relative-speed vehicles** can use an asymmetric longitudinal inflation proportional to relative closing speed $\max(0, v_{\text{rel}}) \cdot \tau_{\text{react}}$.
- **Low-probability secondary modes** (e.g., an oncoming car possibly turning left at a junction) enter with probability-weighted soft barrier penalties rather than hard constraints over the far horizon, while remaining hard over the short shared-contingency prefix ($t_k \le 1.0\text{ s}$).

#### 5. Terminal Safety / Inevitable Collision State (ICS) Condition
To ensure the vehicle never arrives at the end of its 4 s horizon traveling too fast to stop before a static blockage, red light, or destination:
$$v_N^2 \le 2 \, a_{\text{brake,safe}} \, \max(0, \; d_{\text{clear}}(\mathbf{x}_N))$$
where $d_{\text{clear}}(\mathbf{x}_N)$ is the remaining unobstructed distance ahead along the corridor (or distance to destination if within horizon). This mathematically guarantees that a brake-to-stop trajectory always exists from $\mathbf{x}_N$ (Fraichard & Asama, 2004).

### 4.6 Unified Objective Function

Minimize the finite-horizon discrete cost over $\mathbf{X} = \{\mathbf{x}_0 \dots \mathbf{x}_N\}, \mathbf{U} = \{\mathbf{u}_0 \dots \mathbf{u}_{N-1}\}$:
$$J(\mathbf{X}, \mathbf{U}) = \Phi(\mathbf{x}_N) + \sum_{k=0}^{N-1} \ell_k(\mathbf{x}_k, \mathbf{u}_k)$$

Each stage cost $\ell_k$ is a smooth, twice-differentiable sum of physically meaningful terms (no discrete if/else mode switches):

$$\ell_k(\mathbf{x}_k, \mathbf{u}_k) = \ell_{\text{ref}} + \ell_{\text{speed}} + \ell_{\text{smooth}} + \ell_{\text{corridor}} + \ell_{\text{buffer}} + \ell_{\text{cont}}$$

1. **Reference Spine & Progress Cost ($\ell_{\text{ref}}$):**
   Project $\mathbf{p}_k = (x_k, y_k)$ onto the smoothed $C^2$ GPS reference spine $\mathbf{r}(s)$ (yielding station $s_k$, signed lateral offset $d_k$, and tangent $\theta_r(s_k)$):
   $$\ell_{\text{ref}}(\mathbf{x}_k) = w_d \, \rho_{\text{Huber}}(d_k - d_{\text{pref}}(s_k)) + w_\theta \left(1 - \cos(\theta_k - \theta_r(s_k))\right) - w_{\text{prog}} (s_{k+1} - s_k)$$
   Using a **pseudo-Huber loss** $\rho_{\text{Huber}}(e) = \delta_H^2 (\sqrt{1 + (e/\delta_H)^2} - 1)$ on lateral deviation is crucial: it gently centers the car inside its lane for small errors, while growing only *linearly* during necessary wide detours (overtaking or bypassing a pileup) instead of quadratically fighting the maneuver.
2. **Speed Tracking Cost ($\ell_{\text{speed}}$):**
   $$\ell_{\text{speed}}(\mathbf{x}_k) = w_v (v_k - v_{\text{ref}}(s_k))^2$$
   where $v_{\text{ref}}(s_k) = \min(v_{\text{cruise}}, v_{\text{road}}(s_k), v_{\text{arrival}}(s_k))$ is the mission cruise speed (`Normal` vs. `Hurry`) smoothly tapered near the destination. Note: cornering speed caps are **not** hardcoded here—they emerge automatically from the friction ellipse constraint $g_{\text{fric}} \le 0$ and lateral jerk regularization!
3. **Comfort & Control Smoothness ($\ell_{\text{smooth}}$):**
   $$\ell_{\text{smooth}}(\mathbf{x}_k, \mathbf{u}_k) = w_a a_k^2 + w_j j_k^2 + w_\delta \delta_k^2 + w_{\omega} \omega_{\delta,k}^2 + w_{\text{lat}} a_{\text{lat}}(\mathbf{x}_k)^2$$
4. **Graduated Drivable-Space / Semantic Potential ($\ell_{\text{corridor}}$):**
   A smooth piecewise-quadratic potential over signed lateral offset $d_k$ encoding road structure *without* hard lane walls:
   - Inside forward lanes $[d_{\text{fwd,L}}, d_{\text{fwd,R}}]$: $0$ extra penalty.
   - Inside opposing lanes $[d_{\text{opp,L}}, d_{\text{fwd,L}})$: moderate smooth penalty $w_{\text{opp}} (d_{\text{fwd,L}} - d_k)^2$ (allows passing when clear, strongly prefers returning to forward lane).
   - Shoulder / sidewalk beyond road edge: steep smooth penalty $w_{\text{off}} \max(0, |d_k| - d_{\text{road}})^2$ (used only if the entire carriageway is blocked).
5. **Soft Safety Clearance Buffer ($\ell_{\text{buffer}}$):**
   Smooth quadratic hinge penalty when $d_{\text{ESDF}}(\mathbf{p}_c^{(i)}) < r_c + d_{\text{buf}}$ or dynamic ellipse distance enters the comfort buffer, naturally keeping generous clearance in open space while allowing compression in narrow gaps.
6. **Temporal Continuity / Hysteresis Cost ($\ell_{\text{cont}}$):**
   When a valid previous optimal trajectory $\mathbf{x}^{\text{prev}}$ exists (shifted forward by $\Delta t_{\text{elapsed}}$):
   $$\ell_{\text{cont}}(\mathbf{x}_k) = w_{\text{prev}} \, \gamma^k \, \|\mathbf{p}_k - \mathbf{p}^{\text{prev}}(t_0 + k\Delta t)\|^2$$
   with temporal decay $\gamma \in (0.85, 0.95)$ emphasizing near-term consistency while letting the far horizon adapt freely. Across homotopy candidates, a non-previous homotopy class $h \neq h_{\text{prev}}$ must beat the warm-started previous homotopy class by at least a relative hysteresis margin $J_h + \Delta J_{\text{switch}} < J_{\text{prev}}$ (e.g., $\Delta J_{\text{switch}} = 5\text{–}10\%$ of $J_{\text{prev}}$) unless the previous class violates hard constraints.
7. **Terminal Cost ($\Phi(\mathbf{x}_N)$):**
   Penalizes residual lateral error, heading error, speed deviation, and remaining distance to destination (cost-to-go along the GPS route), ensuring the planner always prefers trajectories that end well-aligned for the next horizon.

### 4.7 Optimization Methods (Front-End, Back-End & Actuation)

#### Stage A: Multi-Homotopy Front-End
1. **Smoothed Reference Spine:** Fit a continuous arc-length parameterized $C^2$ cubic/quintic spline through the GPS `RoadAhead::waypoints` (reusing and upgrading `Guide` in [path_geometry.h](../modpack/mods/ask-for-ride/path_geometry.h) so curvature $\kappa_r(s)$ is well-defined even across sharp corners).
2. **Conformal Spatiotemporal Corridor Search (On-Road):**
   - Discretize the forward corridor into $L = 4\text{–}6$ longitudinal stations ($s \in [0, 50\text{ m}]$) and $D = 7\text{–}11$ lateral offsets (lane centers + obstacle gap centers + roadside shoulder, similar to `local_paths.cpp`), augmented with **discrete arrival-time / speed slices** (3–4 velocity profiles: cruise, slow-follow, yield-stop) via dynamic programming over $(s_l, d_m, t_q)$.
   - Group feasible reaching trajectories by **topological homotopy signature** (left/right winding sign around each major blocking obstacle, following Rösmann et al., 2017) and keep the top $K-1$ (typically 2) lowest-cost distinct homotopy classes (e.g., *Follow/Yield* + *Best Pass Left* or *Best Pass Right*).
   - Always include **Seed 0** (the time-shifted previous ALTRO solution, extrapolated at the tail).
3. **Bidirectional Hybrid A\* Fallback (Deadlock / Unstructured / Off-Route):**
   - Triggered automatically if (a) GPS road match is absent, or (b) all forward ALTRO candidates violate hard collision constraints or achieve $< d_{\min}$ forward progress over the horizon while ego is near rest ($v < 1.5\text{ m/s}$).
   - Runs a bounded A\* search over $(x, y, \theta, \text{dir} \in \{+1, -1\})$ on the local ESDF ($0.5\text{ m} \times 0.5\text{ m} \times 15^\circ$ grid, 6 motion primitives: forward/reverse $\times$ left/straight/right) with a 2D Dijkstra obstacle-aware heuristic + Reeds-Shepp analytic expansion shots toward the nearest unobstructed road spine node.
   - Splits the resulting path at gear-change cusps ($v = 0$) and feeds the **first continuous-gear segment** (ending at the cusp stop pose) as the initial seed to ALTRO.

#### Stage B: Cartesian Augmented-Lagrangian iLQR (ALTRO) Back-End
For each candidate seed $(\mathbf{X}^{(0)}, \mathbf{U}^{(0)})$, form the Augmented Lagrangian:
$$\mathcal{L}_A(\mathbf{X}, \mathbf{U}; \boldsymbol{\lambda}, \boldsymbol{\rho}) = J(\mathbf{X}, \mathbf{U}) + \sum_{k=0}^{N} \left[ \boldsymbol{\lambda}_k^T \mathbf{g}_k + \frac{1}{2} \mathbf{g}_k^T I_{\boldsymbol{\rho},k} \mathbf{g}_k \right]$$
where active inequality penalty matrix $I_{\boldsymbol{\rho},k}$ has diagonal entries $\rho_{k,i}$ if $g_{k,i}(\mathbf{x}_k, \mathbf{u}_k) > 0$ or $\lambda_{k,i} > 0$, and $0$ otherwise (Howell et al., 2019).

- **Inner Loop (iLQR, 3–6 iterations per outer step):**
  1. *Linearize dynamics* $(A_k, B_k)$ and compute *quadratic expansion* of $\mathcal{L}_A$ ($\ell_x, \ell_u, \ell_{xx}, \ell_{uu}, \ell_{ux}$) along the nominal trajectory (using Gauss-Newton Hessians $J_g^T I_\rho J_g$ for constraints so all Hessians remain positive semi-definite!).
  2. *Backward Riccati Pass* ($k = N-1 \dots 0$):
     $$Q_x = \ell_x + A_k^T V_x', \qquad Q_u = \ell_u + B_k^T V_x'$$
     $$Q_{xx} = \ell_{xx} + A_k^T V_{xx}' A_k, \qquad Q_{uu} = \ell_{uu} + B_k^T (V_{xx}' + \mu I) B_k, \qquad Q_{ux} = \ell_{ux} + B_k^T (V_{xx}' + \mu I) A_k$$
     Solve the $2 \times 2$ linear system directly in closed form (no LAPACK/Cholesky library needed!):
     $$\mathbf{k}_k = -Q_{uu}^{-1} Q_u, \qquad K_k = -Q_{uu}^{-1} Q_{ux}$$
     Update value-function expansion $V_x, V_{xx}$ using Joseph-form / standard Riccati recursion with Levenberg-Marquardt regularization $\mu$.
  3. *Forward Rollout with Armijo Backtracking Line Search* ($\alpha \in \{1, 0.5, 0.25, 0.125\}$):
     $$\mathbf{u}_k^{\text{new}} = \mathbf{u}_k + \alpha \mathbf{k}_k + K_k (\mathbf{x}_k^{\text{new}} - \mathbf{x}_k), \qquad \mathbf{x}_{k+1}^{\text{new}} = f(\mathbf{x}_k^{\text{new}}, \mathbf{u}_k^{\text{new}})$$
- **Outer Loop (AL Dual Update, 2–3 outer iterations):**
  $$\lambda_{k,i} \leftarrow \max(0, \; \lambda_{k,i} + \rho_{k,i} g_{k,i}), \qquad \rho_{k,i} \leftarrow \min(\rho_{\max}, \; \phi_\rho \rho_{k,i})$$
- **Warm-Starting & Real-Time Anytime Termination:** Because Seed 0 is the shifted previous solution, ALTRO typically converges in **3–5 total iLQR iterations** during steady driving, and is strictly time-bounded (e.g., max 12 inner iterations per seed) so worst-case runtime is deterministic and bounded.

#### Stage C: Closed-Loop Riccati Tracking & Calibrated GTA SA Inverse Actuation
Between planning cycles (e.g., planner runs every 50–100 ms; GTA physics runs at 50 Hz / 20 ms), evaluate the active optimal trajectory at elapsed offset $\tau = t - t_{\text{plan}}$:
1. **Interpolate nominal state/control/gain** $(\mathbf{x}^*(\tau), \mathbf{u}^*(\tau), K(\tau))$ and compute the closed-loop optimal command:
   $$\mathbf{u}_{\text{cmd}} = \mathbf{u}^*(\tau) + K(\tau) (\mathbf{x}_{\text{obs}} - \mathbf{x}^*(\tau))$$
   yielding target steering angle $\delta_{\text{cmd}} = \text{clamp}(\delta_{\text{obs}} + \omega_{\delta,\text{cmd}} \Delta t_{\text{ctrl}}, -\delta_{\max}, \delta_{\max})$ and target longitudinal acceleration $a_{\text{cmd}} = a_{\text{obs}} + j_{\text{cmd}} \Delta t_{\text{ctrl}}$.
2. **Inverse GTA SA Actuation Model:** Convert $(a_{\text{cmd}}, \delta_{\text{cmd}})$ into `drive::ControlOverride`:
   - Compensate for road pitch $\phi$ and aerodynamic/rolling drag:
     $$a_{\text{net}} = a_{\text{cmd}} + g \sin\phi + c_0 \operatorname{sgn}(v) + c_2 v |v| + \hat{d}_a$$
     where $\hat{d}_a$ is a slow, bounded disturbance observer (integral term on observed vs. predicted $\dot{v}$) that automatically absorbs inaccuracies in `tHandlingData` across all ~200 GTA vehicle models!
   - Map $a_{\text{net}}$ to `gasPedal` $\in [-1, 1]$ and `brakePedal` $\in [0, 1]$ using vehicle-class calibrated gains $(k_{\text{gas}}(v), k_{\text{brake}})$ identified offline from recorded gameplay, engaging `handbrake = 1` strictly when $|v| < 0.25\text{ m/s}$ and $v^*(\tau) \approx 0$.
   - Map $\delta_{\text{cmd}}$ directly to `steerAngle` (in radians, accounting for GTA's speed-dependent steering response).
3. **Deterministic Last-Line Safety Shield (< 0.05 ms):** Before writing actuators, verify immediate 1-step time-to-collision (TTC) against the ESDF and raw closest dynamic boxes; if an unmodeled sudden collision threat appears mid-cycle (e.g., a ped jumps directly in front of the bumper between planner ticks), override longitudinal command with full service braking while preserving feasible steering.

---

## 5. Proposed Algorithm Interfaces & Data Flow

### 5.1 Design Principles
- **Pure, deterministic functions** with explicit inputs and outputs: no globals, no hidden caches, no clock reads, no RNG, no game-memory pointers inside `askride::planning`.
- **Two distinct update frequencies:**
  - `PlanStep(...)`: 10–20 Hz (50–100 ms), budget **1.5–3.5 ms** on 32-bit x86.
  - `ComputeControl(...)`: 50 Hz (GTA physics tick), budget **< 0.1 ms**.
- **Preallocated scratch workspace (`PlannerScratch`):** Optional reusable arena passed by pointer so live GTA runs incur **zero heap allocations** per tick, while offline tests can use default-constructed workspaces with identical bit-for-bit output.

### 5.2 Proposed C++20 Interface (`askride::planning`)

```cpp
#pragma once
#include "world_snapshot.h"
#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace askride::planning {

enum class DriveIntent : uint8_t {
    HoldStopped = 0,
    CruiseNormal,
    CruiseHurry,
    PullOver,
};

struct MissionGoal {
    DriveIntent intent = DriveIntent::CruiseNormal;
    float desiredSpeedMps = 18.0f;
    float arrivalRadiusM = 18.0f;
    bool allowOpposingLanePass = true;
    bool allowShoulderBypass = true;
    bool allowReverseRecovery = true;
};

struct TrajectoryKnot {
    float tSec{};          // time offset from snapshot gameMs
    Vec3 position;         // world XYZ (or ego-local + origin in PlanOutput)
    float headingRad{};    // GTA convention (0 = +Y North, + = left)
    float speedMps{};      // signed longitudinal speed (+ fwd, - rev)
    float accelMps2{};     // longitudinal acceleration
    float steerRad{};      // front wheel steering angle (+ left)
    float jerkMps3{};      // control u[0]
    float steerRateRadS{}; // control u[1]
    std::array<float, 12> feedbackGainK{}; // 2x6 Riccati gain K_k (row-major)
};

enum class PlanMode : uint8_t {
    OnRoadOptimal = 0,
    ReverseRecovery,
    EmergencyBrake,
    HoldStopped,
};

struct HomotopySignature {
    uint64_t obstacleSideHash{}; // deterministic winding/side hash around key blockers
    int8_t gear = 1;             // +1 forward, -1 reverse
    bool operator==(const HomotopySignature&) const = default;
};

struct PlannedTrajectory {
    HomotopySignature topology;
    PlanMode mode = PlanMode::OnRoadOptimal;
    uint32_t planGameMs{};
    Vec3 localOrigin;                    // world origin of ego-local frame
    float totalCost{};
    float maxConstraintViolation{};
    float minStaticClearanceM{};
    float minDynamicClearanceM{};
    std::vector<TrajectoryKnot> knots;   // size N + 1
};

// Explicit persistent state owned by caller (live runtime or closed-loop sim).
struct PlannerState {
    std::optional<PlannedTrajectory> activePlan;
    uint32_t lowProgressSinceMs{};
    uint32_t lastPlanGameMs{};
    int consecutiveInfeasibleCount{};
};

struct PlannerConfig {
    int horizonSteps = 40;
    float dtSec = 0.10f;
    float esdfExtentM = 60.0f;
    float esdfResolutionM = 0.25f;
    int maxHomotopySeeds = 3;
    int maxAltroOuterIters = 3;
    int maxAltroInnerIters = 6;
    float hysteresisSwitchRatio = 0.08f; // new homotopy must beat prev by 8%
    // Objective weights & physical safety margins...
    float staticHardClearanceM = 0.15f;
    float staticSoftBufferM = 0.65f;
    float dynamicSafeClearanceM = 0.45f;
    float pedSafeClearanceM = 0.90f;
    float huberLateralDeltaM = 1.5f;
    float wLateral = 1.0f, wHeading = 4.0f, wProgress = 2.0f, wSpeed = 1.5f;
    float wAccel = 0.5f, wJerk = 0.8f, wSteer = 0.5f, wSteerRate = 2.0f, wLatAccel = 0.6f;
    float wOpposingLane = 6.0f, wOffRoad = 25.0f, wContinuity = 1.5f;
};

struct PlannerDiagnostics {
    float esdfBuildUs{}, predictionUs{}, frontEndUs{}, altroUs{};
    int seedsEvaluated{}, hybridAStarTriggered{};
    std::vector<PlannedTrajectory> rejectedCandidates; // for offline HTML visualizer
};

struct PlanOutput {
    PlannedTrajectory trajectory;
    PlannerState nextState;
    PlannerDiagnostics diag; // populated only when diagnostics requested
};

// Optional preallocated arena (zero heap allocations in live game).
struct PlannerScratch;

// Pure, deterministic high-level motion planner (10-20 Hz).
[[nodiscard]] PlanOutput PlanStep(
    const WorldSnapshot& world,
    const MissionGoal& goal,
    const PlannerState& prevState,
    const PlannerConfig& config,
    bool emitDiagnostics = false,
    PlannerScratch* scratch = nullptr);

// --- Fast inner-loop feedback & inverse actuation (50 Hz) ---

struct ControllerState {
    float accelDisturbanceEstMps2{}; // bounded integral observer for GTA handling mismatch
    float prevSteerCmdRad{};
    uint32_t lastTickGameMs{};
};

struct ControlCommand {
    float steerAngleRad{};
    float gasPedal{};      // [-1, +1]
    float brakePedal{};    // [0, +1]
    bool handbrake{};
    bool safetyShieldActive{};
    ControllerState nextState;
};

// Pure, deterministic low-level tracker + inverse GTA actuation map (< 0.1 ms).
[[nodiscard]] ControlCommand ComputeControl(
    const Vehicle& ego,
    const PlannedTrajectory& plan,
    uint32_t nowGameMs,
    float roadPitchRad,
    const ControllerState& prevCtrl,
    const PlannerConfig& config);

} // namespace askride::planning
```

### 5.3 Internal Module Pipeline & Compute Budget (32-bit x86)

| Stage | Algorithm | Complexity | Target Budget (Typical) | Worst-Case Cap |
|---|---|---|---|---|
| **1. Elevation & Local ESDF** | Filter `SolidPart` OBBs to deck band; rasterize into $240 \times 240$ grid (0.25 m); 2-pass Felzenszwalb-Huttenlocher exact EDT | $O(G^2)$ ($G=240$, ~57k cells; or $160 \times 160$ at 0.35 m = 25k cells) | 0.25–0.45 ms | 0.7 ms |
| **2. Dynamic Prediction** | Road-graph exit lookup + CV/CTRA rollout + time-growing semi-axes for $\le 32$ relevant agents | $O(N_{\text{obs}} \cdot N)$ | 0.05–0.10 ms | 0.2 ms |
| **3. On-Road SpT Front-End** | $C^2$ spine fit + 5-layer $(s, d, t)$ DP + H-signature deduplication $\to$ top 2 seeds (+ Seed 0) | $O(L \cdot D^2 \cdot Q)$ | 0.25–0.50 ms | 0.8 ms |
| **4. Cartesian ALTRO Back-End** | 2–3 seeds $\times$ $\le 12$ iLQR iterations ($n=6, m=2, N=40$, closed-form $2 \times 2$ inverse) | $O(K \cdot I \cdot N \cdot n^3)$ | 0.80–1.50 ms | 2.5 ms |
| **4b. Hybrid A\* Fallback** | Triggered *only* when forward seeds stall/fail; bounded node expansion (e.g., $\le 2000$ pops) + Reeds-Shepp shots | $O(V \log V)$ bounded | 0 ms (typical) | 4.0–6.0 ms (rare, while near rest) |
| **5. Riccati + Inverse Map** | Linear knot interpolation + $2 \times 6$ mat-vec + inverse pedal map + 1-step TTC shield | $O(1)$ | 0.02–0.05 ms | 0.1 ms |
| **Total (Normal Tick)** | | | **1.4–2.6 ms** | **< 4.0 ms** |

*(Note: At 0.35 m grid resolution over $56\text{ m} \times 56\text{ m}$, $G = 160$ gives 25,600 cells—fitting entirely inside L1/L2 CPU cache (~100 KB for `float` distance field) and executing the separable 1D parabola EDT in < 0.2 ms on any x86 CPU from the last 15 years.)*

---

## 6. Necessary Additions to the Existing World Model

Inspecting [world_snapshot.h](../modpack/mods/ask-for-ride/world_snapshot.h), [ride_model.py](../tools/gameplay_tests/ride_model.py), [RideRecorder.cpp](../tools/gameplay_tests/probe/RideRecorder.cpp), and [ride_assets.py](../tools/gameplay_tests/ride_assets.py) reveals an already strong foundation (immutable values, 3D `Pose`, asymmetric `Bounds`, DFF wheel positions, COL2/3 `SolidPart` boxes, and `RoadLink`/`Lane` graphs). However, six specific world-model gaps currently prevent intelligent driving from emerging purely mathematically and should be added—both to the live capture (`RideRecorder.cpp` / runtime adapter) and to `WorldSnapshot`:

### 6.1 Calibrated Vehicle Dynamic Envelopes (`VehicleProfile`)
- **Current gap:** `VehicleProfile` has `maxBrakingMps2` and `maxLateralMps2`, which are currently `std::nullopt` (`docs/ask-for-ride.md:110` notes handling coefficients are raw engine values). Furthermore, `m_fEngineAcceleration`, `m_fMaxVelocity`, `m_fDragMult`, `driveType` (FWD/RWD/4WD), and `centerOfMass` from `tHandlingData` are not captured at all.
- **Required additions:**
  - Capture raw `tHandlingData` longitudinal/stability fields: `engineAcceleration`, `maxVelocity`, `dragMult`, `driveType` (FWD/RWD/4WD), `centerOfMass` (`Vec3`), `suspensionUpper/Lower` or roll stiffness proxy.
  - Populate calibrated physical envelopes (identified offline from recorded GTA gameplay via system identification, with class defaults as fallback): `maxAccelMps2`, `maxBrakingMps2`, `maxLateralMps2`, `maxSteerRateRadS`, `understeerGradient`, and `brakePedalGain / gasPedalGain`.
  - Include `frontAxleYM` alongside `rearAxleYM` (already available from DFF wheel dummies) so multi-circle placement and CG fraction are exact.

### 6.2 Drivable Surface Semantics, Road Width & Pavement/Water Boundaries
- **Current gap:** As documented in [ask-for-ride.md](../docs/ask-for-ride.md#L116), *"Physical road widths and speed limits remain unknown... Paths can encroach on the opposing lane or leave the road; the recording does not identify safe pavement or sidewalks."* Without knowing where the asphalt ends and sidewalks, walls, cliffs, or water begin, any mathematical optimizer will treat sidewalks and opposing lanes identically to road shoulders.
- **Required additions:**
  - **Road width & lane geometry on `RoadLink` / `Waypoint`:** Extract GTA `CPathNode::m_nRoadWidth` (`+0x1A` in `CPathNode`, verified against 1.0 US) and `CNodeAddress` flags (highway, off-road, water, dead-end, one-way) to populate `Waypoint::widthM` and explicit signed lateral bounds `[leftRoadEdgeM, rightRoadEdgeM]` per link.
  - **COL surface material tags on `SolidPart` / local ground grid:** GTA SA's COL2/3 faces carry a **surface material ID** (`SURFACE_TARMAC`, `SURFACE_PAVEMENT`, `SURFACE_GRASS`, `SURFACE_WATER`, etc.). Exporting either a coarse local surface-type grid (or road-edge curb segments extracted from tarmac-to-pavement transitions) lets the optimizer assign continuous, physically grounded semantic costs (asphalt = 0, sidewalk = high, water/dropoff = hard forbidden) with zero hardcoded street rules.

### 6.3 Traffic Control & Intersection Semantics
- **Current gap:** `WorldSnapshot` contains no traffic light state, stop-line locations, or junction right-of-way metadata. Currently `traffic_plan.cpp` tries to guess intersections purely from a heading kink over 12 m and cannot tell why ambient cars are stopped at a green-vs-red light (`docs/ask-for-ride.md:45`).
- **Required additions:**
  - **Traffic light state (`TrafficSignal`):** Read GTA SA's global traffic-light cycle (`CTrafficLights::LightForCars1`, `LightForCars2` in 1.0 US) and associate each `Waypoint` junction with its active signal orientation/phase (`Green / Yellow / Red / Unknown`) and stop-line station $s_{\text{stop}}$. In the OCP, a red light simply becomes a virtual static wall at $s_{\text{stop}}$ (or soft cost in `Hurry` mode if red-light running is allowed!).
  - **Road-node connectivity beyond the route:** Ensure `Waypoint::exits` includes **incoming cross-road links** at intersections (not only outgoing exits from route nodes) so the dynamic predictor knows which cross-traffic cars are approaching the ego corridor vs. turning away.

### 6.4 Complete, Elevation-Accurate Static Geometry & Terrain Slope
- **Current gap:**
  1. `RideRecorder.cpp` queries `FindObjectsInRange` (`0x564A20`) capped at `kMaxObjects = 512` by entity origin (`coverage.objects_at_capacity` can trigger in dense Downtown LS), and large building models whose origin is > 60 m away can have walls intruding inside the 60 m bubble.
  2. Road elevation is interpolated linearly between sparse `Waypoint` nodes; actual ground pitch/roll and curb drops between nodes are unobserved.
- **Required additions:**
  - Increase query range for large static building/road-deck models (or maintain an offline/runtime spatial R-tree index of static IPL world geometry keyed by bounding-box intersection rather than entity origin), eliminating `objects_at_capacity` dropouts.
  - Add **local terrain height/normal samples** or `egoRoadPitchRad` / `egoGroundNormal` (from GTA wheel contact normals / `CWorld::FindGroundZFor3DCoord`) to `WorldSnapshot`, ensuring accurate longitudinal gravity compensation on San Fierro hills and Downtown ramps.
  - Add a **vertical clearance flag** or preserve full 3D `SolidPart` bounds for overhead bridges/tunnels (already partially present via `solids`, but needs exact ego roof height `bounds.max.z` filtering consistently).

### 6.5 Dynamic Agent State & Motion History
- **Current gap:** `WorldSnapshot` contains instantaneous velocity and angular velocity per vehicle/pedestrian, plus potentially stale `autopilotHints`. It has no observed linear acceleration, brake-light/indicator state, or short track history.
- **Required additions:**
  - Add optional **filtered acceleration** (`accelMps2`) and **yaw rate** (already in `angularVelocityRadS.z`) per `Vehicle`, computed deterministically by a lightweight constant-acceleration / α-β filter across frames in the snapshot adapter (or passed via explicit `TrackerState` inside `PlannerState`).
  - Expose GTA vehicle **brake state / reverse state / turn-signal or autopilot target point** (`CVehicle::m_autoPilot` current/next path node coordinates and `m_nCruiseSpeed`), clearly marked with a validity flag (`status == STATUS_SIMPLE || STATUS_PHYSICS` with active AI driver). Even a 50% reliable intention hint dramatically improves intersection prediction when fused probabilistically into multi-modal prediction.
  - For pedestrians, include **walking/running/entering-vehicle state** (`ePedState` / speed class) so stationary sidewalk pedestrians get a small lateral uncertainty radius while crossing/fleeing pedestrians get a larger avoidance ellipse.

### 6.6 Explicit Separation of `WorldSnapshot` vs. `MissionGoal` & `PlannerState`
- **Keep `WorldSnapshot` purely observational** (exactly as [world_snapshot.h](../modpack/mods/ask-for-ride/world_snapshot.h) already enforces!).
- Pass `MissionGoal` (Normal/Hurry/PullOver, desired cruise speed, optional rule compliance flags) and `PlannerState` (previous optimal trajectory, disturbance estimate) as **explicit separate parameters** to `PlanStep`, keeping every recording replayable under arbitrary driving styles and planner configurations.

---

## 7. Incremental Prototyping & Benchmarking Plan

Testing autonomous driving algorithms directly in live GTA SA from day one is slow and noisy due to randomized ambient traffic. Conversely, **open-loop offline replay alone is deeply misleading**: in open-loop replay, the ego car stays on the *old* heuristic driver's recorded trajectory, so you can never observe closed-loop stability, tracking error, oscillation, or whether an overtaking maneuver actually completes!

We therefore recommend a **4-phase incremental roadmap** that bridges the existing offline replay tools ([ride_paths.cpp](../tools/gameplay_tests/ride_paths.cpp), [ride_world.py](../tools/gameplay_tests/ride_world.py)) into a **deterministic closed-loop simulator** before live GTA integration.

### Phase 0: System Identification & Dataset Enrichment (1–2 weeks)
- **Goal:** Calibrate the physics model and close critical world-model gaps before writing any optimizer.
- **Tasks:**
  1. Fit vehicle dynamics parameters ($a_{\max}(v)$, $a_{\text{brake}}$, $a_{\text{lat,max}}$, $K_{\text{us}}$, steering response lag, drag $c_0, c_2$) across existing recorded runs (`world.jsonl` ego commands vs. observed $\dot{v}, \dot{\theta}$). Measure 1 s and 3 s open-loop prediction RMSE of the calibrated bicycle model vs. actual GTA SA motion.
  2. Extend `RideRecorder.cpp` / `ride_assets.py` / `world_snapshot.h` with road width (`CPathNode`), traffic light phase, COL surface tags, and non-truncated static building bounds.
  3. Record a curated regression corpus (~15–25 diverse runs: Downtown LS dense traffic, Downtown junction ramp, Grove Street staggered queue, San Fierro steep hills, narrow alley blockage, oncoming two-lane road, multi-deck SF airport overpass).
- **Exit Criteria:** Calibrated bicycle model predicts 1.0 s forward GTA vehicle position within $< 0.35\text{ m}$ median error on straight/moderate turns and $< 0.75\text{ m}$ on aggressive turns; zero `objects_at_capacity` dropouts in Downtown recordings.

### Phase 1: ESDF, Predictor & Spatiotemporal Front-End (Offline Open-Loop Replay)
- **Goal:** Upgrade the existing `local_paths.cpp` experimental slot into a **2.5D-filtered ESDF + Multi-Modal Predictor + Spatiotemporal Corridor Lattice** and visualize it in `ride_world.html`.
- **Tasks:**
  1. Implement the local 2D exact EDT ESDF (`0.25–0.35 m`) and render distance contours + ego multi-circle clearances in `ride_world.html`.
  2. Implement the road-graph-informed dynamic predictor and visualize predicted obstacle ellipses at $t = 1, 2, 3\text{ s}$ alongside ground-truth future recorded positions from the recording! Measure **ADE / FDE (Average / Final Displacement Error)** and **95% containment rate** of the uncertainty ellipses against ground-truth recorded GTA traffic.
  3. Extend the spatial lattice into $(s, d, t)$ with H-signature homotopy clustering; verify on all recorded stall frames (e.g., `#run=a065bf2b&frame=328`, Downtown junction failures) that valid pass/follow/yield homotopy seeds are discovered in $< 1.0\text{ ms}$.
- **Exit Criteria:** Prediction ellipses contain $\ge 90\%$ of ground-truth vehicle centers at $t=2.0\text{ s}$ without excessive width ($\sigma_{\perp,\max} \le 1.2\text{ m}$); ESDF + Predictor + Front-End p99 latency $< 1.5\text{ ms}$ on 32-bit x86.

### Phase 2: Cartesian ALTRO/CILQR Back-End + Hybrid A\* (Offline Open-Loop & Closed-Loop Log-Sim)
- **Goal:** Implement the pure C++20 ALTRO solver and Bidirectional Hybrid A\* fallback, and test them in a **deterministic C++ Closed-Loop Log Simulator** before touching GTA SA.
- **Closed-Loop Surrogate Simulator Design:**
  - **Ego plant:** Calibrated GTA SA vehicle model (from Phase 0) with realistic steering lag, grade gravity, actuator saturation, and injected process noise / parameter mismatch ($\pm 20\%$ friction and braking perturbation) to test robustness.
  - **World & Traffic:** Two complementary modes:
    1. *Log-replay traffic with reactive IDM longitudinal yield:* Other vehicles follow their recorded trajectories from `world.jsonl`, augmented with a simple Intelligent Driver Model (IDM) braking rule when ego enters directly ahead of them (mirroring GTA ambient AI's basic braking behavior without needing the full game engine).
    2. *Synthetic adversarial scenarios (CommonRoad-style unit tests):* Staggered 8-car queue, sudden pedestrian step-out, oncoming passing dilemma, 90° blind intersection, U-shaped dead-end requiring a 3-point reverse turn, and San Fierro 20% grade hill.
- **Quantitative KPIs (Closed-Loop Sim):**
  - **Safety:** 0 static collisions, 0 ego-at-fault dynamic collisions, minimum static/dynamic clearance distribution.
  - **Progress & Efficiency:** Completion rate (target 100% on synthetic suite, $\ge 95\%$ on log-sim routes), median travel time vs. baseline.
  - **Smoothness & Stability:** RMS longitudinal jerk ($< 2.5\text{ m/s}^3$ Normal), RMS lateral jerk, homotopy-switch count per minute ($< 2$/min in steady traffic), steering reversal rate.
  - **Compute & Determinism:** Bit-for-bit identical output across repeated runs; 32-bit x86 p50 $< 2.0\text{ ms}$, p99 $< 4.0\text{ ms}$ (excluding rare Hybrid A\* recovery, capped $< 8\text{ ms}$).
- **Exit Criteria:** All synthetic adversarial scenarios pass (including multi-point reverse recovery out of a dead end with zero hardcoded recovery states); zero solver divergences/NaNs across 10,000+ frames.

### Phase 3: Shadow Mode & Live GTA SA Integration
- **Goal:** Run the new planner inside `AskForRide.asi` via `CoopGetVehicleDriveApiV1` and validate on the live gameplay benchmark suite.
- **Tasks:**
  1. **Shadow-mode verification first:** Run `PlanStep` live in GTA alongside the old driver (without commanding actuators) to verify real-time CPU overhead, frame pacing, and live-vs-recorded snapshot parity.
  2. **Closed-loop live execution:** Connect `ComputeControl` (Riccati feedback + calibrated inverse actuation map + disturbance observer + TTC safety shield) to `setControlOverride`.
  3. **Live Regression & Benchmark Suite** (from [ask-for-ride.md](../docs/ask-for-ride.md)):
     - `ask-for-ride/overtake-stopped-car`
     - `ask-for-ride/dense-traffic` (8 staggered cars on Grove Street, $\ge 14\text{ m/s}$, $< 8.5\text{ s}$)
     - `ask-for-ride/san-fierro-hill-ride` (steep elevation & pitch filtering)
     - `ask-for-ride/obstacle-and-recovery` (deadlock & Hybrid A\* reverse recovery)
     - `ask-for-ride/downtown-junction --benchmark` (target: 5/5 passes, zero emergency repositions)
     - `ask-for-ride/downtown-traffic --benchmark` (target: $\ge 4/5$—ideally 5/5—passes vs. legacy 2/5, median time $< 75\text{ s}$, health $\ge 850$, zero emergency repositions).
  4. **Cross-vehicle generalization test:** Test across distinct GTA vehicle classes (compact sedan, heavy RWD muscle car, long truck/van, motorcycle) with **zero per-car heuristic tuning**—verifying that `VehicleProfile` envelopes and the disturbance observer adapt automatically.

---

## 8. Known Limitations & Failure Modes

No non-ML mathematical architecture is immune to edge cases, particularly inside a 2004 arcade game engine with imperfect world introspection. Below are the known limitations of the recommended architecture and their principled mitigations:

1. **GTA SA Physics & Tire-Slip Mismatch at Extreme Speeds / Drifting**
   - *Failure mode:* In `Hurry` mode ($30\text{–}38\text{ m/s}$) on loose surfaces (dirt/sand) or in high-power RWD cars, GTA SA vehicles can initiate heavy oversteer slides or airborne jumps over hill crests where the kinematic/understeer bicycle model no longer matches reality.
   - *Mitigation:* Enforce conservative, surface-aware friction-ellipse limits $a_{\text{lat,max}}$ (attenuated on low-grip COL surfaces like grass/dirt), add a **yaw-rate error damping term** inside the 50 Hz inner controller to catch incipient oversteer early, and pause aggressive throttle/steering commands whenever wheel contact is lost (`!allWheelsOnGround` / airborne pitch).

2. **Non-Interactive Prediction & Sudden Unsignaled GTA Traffic Maneuvers**
   - *Failure mode:* GTA SA ambient vehicles sometimes make abrupt lane changes, slam brakes for invisible panic events, or accelerate into intersections without following traffic laws. A purely deterministic predictor cannot foresee zero-warning swerves 2 s ahead; overly wide uncertainty tubes instead cause the **freezing robot problem** in dense traffic.
   - *Mitigation:* Keep uncertainty tubes bounded; rely on **high-frequency replanning (10–20 Hz)** so sudden accelerations are absorbed within 50–100 ms; enforce the **terminal brake-safety (ICS) constraint** and the **50 Hz last-line TTC emergency braking shield** for sub-100 ms surprises.

3. **2.5D Elevation Projection Artifacts on Complex Multi-Level Geometry**
   - *Failure mode:* Spiral parking garages, steep stacked highway interchanges (e.g., Mulholland / SF airport decks), or overhanging tree/bridge arches can confuse a single-layer 2.5D height band—either ghost-blocking an open underpass or missing a steep ramp wall.
   - *Mitigation:* Compute the deck reference height $z_{\text{deck}}(x, y)$ strictly along the *locally connected* road segment rather than global XY proximity (matching the 3.5 m deck tolerance already proven in `waypoint/san-fierro-airport-decks`), and filter each `SolidPart` using its true 3D oriented vertical interval relative to the ego car's pitched roof and floor heights.

4. **Incomplete Static World Coverage in Live GTA Streaming**
   - *Failure mode:* `CWorld::FindObjectsInRange` (`0x564A20`) searches by entity origin and can miss huge static terrain meshes (cliffs, concrete medians, road-surface curb meshes) whose model bounds are non-convex or whose origin lies outside 60 m.
   - *Mitigation:* Fuse the 7+ live `CWorld::ProcessLineOfSight` raycasts into the local ESDF as dynamic point-cloud obstacles (with a short temporal persistence buffer in world space), guaranteeing that *any* collidable surface GTA physics sees also appears in the ESDF.

5. **Gear-Change Cusp Timing in Multi-Point Reverse Recovery**
   - *Failure mode:* Smooth gradient-based ALTRO/iLQR cannot smoothly differentiate through a discrete sign flip of velocity ($v: + \to 0 \to -$) to optimize the *exact* cusp location simultaneously with steering.
   - *Mitigation:* Keep Hybrid A\* responsible for choosing cusp poses; optimize only the **current single-gear segment** up to the next $v = 0$ stop pose, then cleanly advance to the next gear segment once $|v| < 0.15\text{ m/s}$ and near the cusp.

6. **Local Infeasibility Under Simultaneous Conflicting Hard Constraints**
   - *Failure mode:* If an NPC car drifts into ego's side or spawns/clips inside ego's safety radius, hard collision constraints start violated at $k = 0$. Naive barrier/hard-constraint solvers blow up or produce NaNs.
   - *Mitigation:* Use **Augmented Lagrangian (ALTRO)**—which remains well-defined even from an initially infeasible state, smoothly pushing the trajectory *out* of violation along the minimum-penetration ESDF/ellipse gradient—paired with soft slack caps and an explicit `PlanMode::EmergencyBrake` fallback if maximum constraint violation at $k \le 5$ remains unacceptable after optimization.

7. **Weight Sensitivity & Multi-Objective Balancing**
   - *Failure mode:* Although the architecture removes scenario-specific `if/else` rules, the relative scaling between objective weights ($w_{\text{prog}}, w_{\text{opp}}, w_{\text{off}}, w_j, w_{\text{prev}}$) still governs driving personality (e.g., aggressive overtaking vs. patient queuing). Poorly scaled weights can make the car either too timid to pass or too eager to clip sidewalks.
   - *Mitigation:* Normalize every objective term to **dimensionless physical units** (e.g., meters normalized by lane width, accelerations normalized by $a_{\max}$, time by horizon $T$), keep the tunable weight vector compact ($\le 10$ physically interpretable weights), and expose only high-level semantic profiles (`CruiseNormal` vs. `CruiseHurry`) backed by automated parameter sweeps on the Phase 2 closed-loop benchmark suite.

8. **32-bit x86 Numerical Precision & Determinism**
   - *Failure mode:* Ill-conditioned Riccati recursions in single-precision `float` can lose symmetry or positive-definiteness in $V_{xx}$; x87 extended-precision registers can introduce compiler-dependent rounding drift.
   - *Mitigation:* Run the tiny ($n=6, m=2$) ALTRO linear algebra in IEEE-754 **`double`** with explicit symmetrization $V_{xx} \leftarrow \frac{1}{2}(V_{xx} + V_{xx}^T)$ and Levenberg-Marquardt regularization $\mu$, while keeping the ESDF grid in `float` for L1/L2 cache density. Compile with `-msse2 -mfpmath=sse` (no `-ffast-math`) for bit-exact deterministic replay.

---

## 9. References

1. Althoff, M., Koschi, M., & Manzinger, S. (2017). *CommonRoad: Composable Benchmarks for Motion Planning on Roads*. IEEE IV Symposium.
2. Chen, J., Zhan, W., & Tomizuka, M. (2019). *Autonomous Driving Motion Planning with Constrained Iterative LQR*. IEEE Transactions on Intelligent Vehicles, 4(2), 244–254.
3. Ding, W., Zhang, L., Chen, J., & Shen, S. (2019). *Safe Trajectory Generation for Complex Urban Environments Using Spatio-Temporal Semantic Corridor*. IEEE RA-L, 4(3), 2997–3004.
4. Dolgov, D., Thrun, S., Montemerlo, M., & Diebel, J. (2010). *Path Planning for Autonomous Vehicles in Unknown Semi-structured Environments*. IJRR, 29(5), 485–501.
5. Dubins, L. E. (1957). *On Curves of Minimal Length with a Constraint on Average Curvature, and with Prescribed Initial and Terminal Positions and Tangents*. American Journal of Mathematics, 79(3), 497–516.
6. Falcone, P., Borrelli, F., Asgari, J., Tseng, H. E., & Hrovat, D. (2007). *Predictive Active Steering Control for Autonomous Vehicle Systems*. IEEE TCST, 15(3), 566–580.
7. Fan, H., Zhu, F., Liu, C., et al. (2018). *Baidu Apollo EM Motion Planner*. arXiv:1807.08048.
8. Felzenszwalb, P. F., & Huttenlocher, D. P. (2012). *Distance Transforms of Sampled Functions*. Theory of Computing, 8(1), 415–428.
9. Ferguson, D., Howard, T. M., & Likhachev, M. (2008). *Motion Planning in Urban Environments*. Journal of Field Robotics, 25(11–12), 939–960.
10. Fox, D., Burgard, W., & Thrun, S. (1997). *The Dynamic Window Approach to Collision Avoidance*. IEEE RAM, 4(1), 23–33.
11. Fraichard, T., & Asama, H. (2004). *Inevitable Collision States — A Step Towards Safer Robots?* Advanced Robotics, 18(10), 1001–1024.
12. Gammell, J. D., Srinivasa, S. S., & Barfoot, T. D. (2015). *Batch Informed Trees (BIT\*): Sampling-based Optimal Planning via the Heuristically Guided Search of Implicit Random Geometric Graphs*. IEEE ICRA.
13. González, D., Pérez, J., Milanés, V., & Nashashibi, F. (2016). *A Review of Motion Planning Techniques for Automated Vehicles*. IEEE T-ITS, 17(4), 1135–1145.
14. Hardy, J., & Campbell, M. (2013). *Contingency Planning Over Probabilistic Obstacle Predictions for Autonomous Road Vehicles*. IEEE T-RO, 29(4), 913–929.
15. Howard, T. M., & Kelly, A. (2007). *Optimal Rough Terrain Trajectory Generation for Wheeled Mobile Robots*. IJRR, 26(2), 141–166.
16. Howell, T. A., Jackson, B. E., & Manchester, Z. (2019). *ALTRO: A Fast Solver for Constrained Trajectory Optimization*. IEEE/RSJ IROS.
17. Karaman, S., & Frazzoli, E. (2011). *Sampling-based Algorithms for Optimal Motion Planning*. IJRR, 30(7), 846–894.
18. Kong, J., Pfeiffer, M., Schildbach, G., & Borrelli, F. (2015). *Kinematic and Dynamic Vehicle Models for Autonomous Driving Control Design*. IEEE IV Symposium.
19. Li, Y., Littlefield, Z., & Bekris, K. E. (2016). *Asymptotically Optimal Sampling-Based Kinodynamic Planning*. IJRR, 35(5), 528–564.
20. McNaughton, M., Urmson, C., Dolan, J. M., & Lee, J.-W. (2011). *Motion Planning for Autonomous Driving with a Conformal Spatiotemporal Lattice*. IEEE ICRA.
21. Paden, B., Čáp, M., Yong, S. Z., Yershov, D., & Frazzoli, E. (2016). *A Survey of Motion Planning and Control Techniques for Self-Driving Urban Vehicles*. IEEE T-IV, 1(1), 33–55.
22. Pivtoraiko, M., Knepper, R. A., & Kelly, A. (2009). *Differentially Constrained Mobile Robot Motion Planning in State Lattices*. Journal of Field Robotics, 26(3), 308–333.
23. Rajamani, R. (2012). *Vehicle Dynamics and Control* (2nd ed.). Springer.
24. Reeds, J. A., & Shepp, L. A. (1990). *Optimal Paths for a Car that Goes Both Forwards and Backwards*. Pacific Journal of Mathematics, 145(2), 367–393.
25. Rösmann, C., Hoffmann, F., & Bertram, T. (2017). *Integrated Online Trajectory Planning and Optimization in Distinctive Topologies*. Robotics and Autonomous Systems, 88, 142–153.
26. Stellato, B., Banjac, G., Goulart, P., Bemporad, A., & Boyd, S. (2020). *OSQP: An Operator Splitting Solver for Quadratic Programs*. Mathematical Programming Computation, 12, 637–672.
27. Trautman, P., & Krause, A. (2010). *Unfreezing the Robot: Navigation in Dense, Interacting Crowds*. IEEE/RSJ IROS.
28. Verschueren, R., Frison, G., Kouzoupis, D., et al. (2022). *acados — a modular open-source framework for fast embedded optimal control*. Mathematical Programming Computation, 14, 147–183.
29. Werling, M., Ziegler, J., Kammel, S., & Thrun, S. (2010 / 2012). *Optimal Trajectory Generation for Dynamic Street Scenarios in a Frenet Frame*. IEEE ICRA 2010; IJRR, 31(3), 346–359 (2012).
30. Williams, G., Drews, P., Goldfain, B., Rehg, J. M., & Theodorou, E. A. (2018). *Information-Theoretic Model Predictive Control: Theory and Applications to Autonomous Driving*. IEEE T-RO, 34(6), 1603–1622.
31. Zhou, J., He, R., Wang, Y., et al. (2020). *DL-IAPS and PJSO: A Path/Speed Decoupled Trajectory Optimization and its Application in Autonomous Driving*. arXiv:2009.11135.
32. Ziegler, J., & Stiller, C. (2009). *Spatiotemporal State Lattices for Fast Trajectory Planning in Dynamic On-Road Driving Scenarios*. IEEE/RSJ IROS.
33. Ziegler, J., & Stiller, C. (2010). *Fast Collision Checking for Intelligent Vehicle Motion Planning*. IEEE IV Symposium.
34. Ziegler, J., Bender, P., Dang, T., & Stiller, C. (2014). *Trajectory Planning for Bertha — A Local, Continuous Method*. IEEE IV Symposium.
