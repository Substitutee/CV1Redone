// Two-camera refinement for a synchronized flash. No waiting for a second view.
#pragma once
#include "room.h"
#include "sight.h"

namespace JointOptical {
struct Frame {
    double flash = -1;
    Pose roomToCamera;
    Lens lens;
    std::vector<P2> dots;
    std::vector<char> busy;
};

struct Candidate { double distance; int light, dot; };

inline bool Match(const Frame& view, const Model& model, const Pose& world,
                  double gate, HandSight& out) {
    const Pose local = view.roomToCamera * world;
    std::vector<Candidate> choices;
    for (int i = 0; i < (int)model.size(); ++i) {
        const V3 point = local(model[i].pos);
        if (point.z < 0.1 || Dot(point, local.Turn(model[i].facing)) > 0.4 * Len(point)) continue;
        const P2 p = view.lens.Project(point);
        for (int j = 0; j < (int)view.dots.size(); ++j) {
            if (view.busy[j]) continue;
            const double dx = view.dots[j].x - p.x, dy = view.dots[j].y - p.y;
            const double d2 = dx*dx + dy*dy;
            if (d2 < gate*gate) choices.push_back({ d2, i, j });
        }
    }
    std::sort(choices.begin(), choices.end(), [](const Candidate& a, const Candidate& b) {
        return a.distance < b.distance;
    });
    std::vector<char> used(model.size()), taken(view.dots.size());
    out.dots.clear(); out.pairs.clear();
    double sum = 0;
    for (const auto& c : choices) {
        if (used[c.light] || taken[c.dot]) continue;
        used[c.light] = taken[c.dot] = 1;
        out.dots.push_back(c.dot);
        out.pairs.push_back({ model[c.light].pos, view.dots[c.dot], 1 });
        sum += c.distance;
    }
    if (out.pairs.size() < 4) return false;
    out.pose = local;
    out.miss = std::sqrt(sum / out.pairs.size());
    return true;
}

// Seed at exposure time. Both cameras contribute pixel errors to the same
// six unknowns, including LEDs visible from only one side of the ring.
inline bool Solve(const Frame& a, const Frame& b, const Model& model,
                  const Pose& seed, HandSight& first, HandSight& second) {
    if (a.flash < 0 || a.flash != b.flash || a.busy.size()!=a.dots.size() ||
        b.busy.size()!=b.dots.size()) return false;
    Pose at = seed;
    for (double gate : {5.0, 3.5, 2.5, 2.0}) {
        if (!Match(a,model,at,gate,first) || !Match(b,model,at,gate,second) ||
            first.pairs.size()+second.pairs.size()<10) return false;
        if (gate == 2.0) return first.miss < 1.0 && second.miss < 1.0;
        std::vector<double> A(36), rhs(6);
        auto add = [&](const Frame& frame, const HandSight& fit) {
            Pose shifted[6];
            constexpr double eps = 1e-6;
            for (int k=0; k<6; ++k) {
                double d[6]{}; d[k]=eps;
                shifted[k]=frame.roomToCamera * Nudged(at,d);
            }
            for (const Pair& pair : fit.pairs) {
                const P2 p = frame.lens.Project(fit.pose(pair.light));
                const double ex=pair.dot.x-p.x, ey=pair.dot.y-p.y;
                const double w=1.5/std::max(1.5,std::hypot(ex,ey));
                double x[6],y[6];
                for (int i=0; i<6; ++i) {
                    const P2 q=frame.lens.Project(shifted[i](pair.light));
                    x[i]=(q.x-p.x)/eps; y[i]=(q.y-p.y)/eps;
                }
                for (int i=0; i<6; ++i) {
                    rhs[i]+=w*(x[i]*ex+y[i]*ey);
                    for (int j=0; j<6; ++j) A[i*6+j]+=w*(x[i]*x[j]+y[i]*y[j]);
                }
            }
        };
        add(a,first); add(b,second);
        if (!Eliminate(A,6,rhs,1)) return false;
        at=Nudged(at,rhs.data());
        if (!(Len(at.t-seed.t)<0.025) || !(Len(at.r[0]-seed.r[0])<0.14) ||
            !(Len(at.r[1]-seed.r[1])<0.14) || !(Len(at.r[2]-seed.r[2])<0.14)) return false;
    }
    return false;
}
} // namespace JointOptical
