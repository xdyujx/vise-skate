// Height above the model's deck reference, sampled on the upper grip
// triangles at 50 mm intervals. Reject points beyond the rounded ends.
float grip_height(float across, float along) {
    constexpr float mm[] = {40.68f,30.99f,18.79f,11.61f,14.24f,15.63f,15.95f,15.95f,15.95f,
                            15.95f,15.95f,15.95f,15.95f,15.51f,14.07f,13.60f,22.56f,33.40f,42.68f};
    const float edge = std::fabs(along);
    if (!(edge < .445f && std::fabs(across) < .111f)) return NAN;
    if (edge > .34f && std::hypot(edge-.34f, across) > .110f) return NAN;
    const float pos = (along+.45f)*20.f;
    const int i = static_cast<int>(pos);
    return .001f*(mm[i] + (pos-i)*(mm[i+1]-mm[i]));
}

// Work in the same model space as the published pose. The two legs must not
// share a vertical offset: at push-off one of them can be in free flight.
struct LegVec {
    float x,y,z;
    LegVec operator+(LegVec b) const {return {x+b.x,y+b.y,z+b.z};}
    LegVec operator-(LegVec b) const {return {x-b.x,y-b.y,z-b.z};}
    LegVec operator*(float t) const {return {x*t,y*t,z*t};}
    float dot(LegVec b) const {return x*b.x+y*b.y+z*b.z;}
    float length() const {return std::sqrt(dot(*this));}
    LegVec cross(LegVec b) const {return {y*b.z-z*b.y,z*b.x-x*b.z,x*b.y-y*b.x};}
    static LegVec read(int i) {
        const auto* p=&g_s.rtr[3*i];
        return {p[0],p[1],p[2]};
    }
    void write(int i) const {
        auto* p=&g_s.rtr[3*i];
        p[0]=x; p[1]=y; p[2]=z;
    }
};

void swing_segment(int bone, LegVec from, LegVec to) {
    const auto v=from.cross(to);
    float dq[4]={v.x,v.y,v.z,from.length()*to.length()+from.dot(to)};
    if (dq[3]<1.e-7f) return;
    qnorm(dq);
    float q[4];
    qmul(dq,&g_s.rq[4*bone],q);
    qnorm(q);
    std::copy_n(q,4,&g_s.rq[4*bone]);
}

// Preserve both segment lengths and the animated knee bend plane. Don't
// introduce a new bend direction when the source leg is already locked.
void shift_ankle(const ContactFit::Foot& f, LegVec shift) {
    if (f.hip<0 || f.knee<0 || !g_s.rok[f.hip] || !g_s.rok[f.knee] || shift.length()<.00005f) return;
    const auto hip=LegVec::read(f.hip), knee=LegVec::read(f.knee), ankle=LegVec::read(f.ankle);
    const auto thigh=knee-hip, shin=ankle-knee, line=ankle-hip;
    const float a=thigh.length(), b=shin.length(), len=line.length();
    if (!(a>.025f && b>.025f && len>.03f)) return;
    const auto bend=thigh-line*(line.dot(thigh)/(len*len));
    const float pole=bend.length();
    if (!(pole>.0001f)) return;
    const float t=std::clamp((pole/(a+b)-.004f)/.035f,0.f,1.f);
    shift=shift*(t*t*(3.f-2.f*t));
    const auto goal=line+shift;
    const float d=goal.length();
    if (!(d>std::fabs(a-b)+.0001f)) return;
    const auto axis=goal*(1.f/d);
    const auto normal=line.cross(thigh);
    const auto side=normal.cross(axis);
    if (!(side.length()>1.e-7f)) return;
    // No correction perpendicular to the requested axis, even at full extension.
    if (d>=a+b-.000001f) return;
    const float reach=d;
    const float along=(a*a-b*b+reach*reach)/(2.f*reach);
    const auto upper=axis*along+side*(std::sqrt(std::max(0.f,a*a-along*along))/side.length());
    const auto target=axis*reach;
    swing_segment(f.hip,thigh,upper);
    swing_segment(f.knee,shin,target-upper);
    (hip+upper).write(f.knee);
    (ankle+shift).write(f.ankle);
    for (int j:f.toes) if (g_s.rok[j]) (LegVec::read(j)+shift).write(j);
}

// Signed offset in deck units. The supplied skater's flat shoe spans
// -73..+231 mm around the ankle, with ToeBase at +144 mm. Use the reach
// ratio as an estimate; marker locations are not the GTA shoe vertices.
float heelward(const float a[3], const float b[3], const ContactFit::Foot& f,
               float size, float legs) {
    if (!(size>0.f && f.reach>.02f && f.pitch==0.f &&
          f.height<=.90f*f.reach && f.ball<=.54f*f.reach)) return 0.f;
    const auto ramp=[](float v) {
        v=std::clamp(v,0.f,1.f);
        return v*v*(3.f-2.f*v);
    };
    const float dx=b[0]-a[0], dz=b[2]-a[2];
    const float length=std::hypot(dx,dz);
    if (!(length>.025f && std::fabs(dx)>.30f*length)) return 0.f;
    const float sign=dx>0.f?1.f:-1.f;
    const auto width=[](float z) {
        const float u=std::max(0.f,std::fabs(z)-.34f);
        return std::sqrt(std::max(0.f,.110f*.110f-u*u));
    };
    // Reject a foot leaving the grip even if the other one is still planted.
    const float h=a[1]-f.height/size-grip_height(a[0],a[2]);
    const float mid=grip_height(a[0]+.5f*dx,a[2]+.5f*dz);
    const float m=.5f*(a[1]+b[1]-(f.height+f.ball)/size)-mid;
    if (!std::isfinite(h+m)) return 0.f;
    const float contactWeight=ramp((.033f-std::max(std::fabs(h),std::fabs(m)))/.018f);
    const float across=sign*a[0], span=std::fabs(dx);
    // Keep the loaded heel patch and its safety margin on the rounded deck.
    const float reserve=width(a[2]-.12f*dz)+across-.12f*span-.09f*length-.004f;
    if (reserve<=0.f) return 0.f;
    const float toe=across+1.6f*span-width(a[2]+1.6f*dz);
    const float heel=.51f*span-across-width(a[2]-.51f*dz);
    const float imbalance=toe-std::max(heel,0.f);
    // On compact feet Toe0 is well behind the end of the shoe. A symmetric
    // extrapolation alone leaves the entire heel reserve unused. Move the
    // stance toward the heel while retaining the loaded patch on the grip.
    const float compact=1.f-ramp((f.reach/legs-.118f)/.020f);
    const float bias=compact*std::min(.020f,.16f*length);
    const float amount=std::min({std::max(bias,.5f*(imbalance-.005f)),reserve,.020f,.16f*length});
    return -sign*amount*contactWeight*ramp((span/length-.30f)/.30f);
}

// Solve the forefoot independently. Sample only the supported part of the
// shoe, including the strip just inside the edge when the toe overhangs.
float toe_depth(const float a[3], const float b[3], float heel, float ball) {
    const float dh=(b[1]-ball)-(a[1]-heel);
    if (!(std::fabs(dh)<.055f && a[1]>.02f && b[1]>-.01f)) return 0.f;
    const float seat=a[1]-heel-grip_height(a[0],a[2]);
    float depth=0.f,clearance=INFINITY;
    for (int j=4;j<=12;++j) {
        const float u=j/12.f;
        const float top=grip_height(a[0]+u*(b[0]-a[0]),a[2]+u*(b[2]-a[2]));
        const float gap=a[1]-heel+u*dh-top;
        if (gap<0 && gap>-.045f) depth=std::max(depth,-gap);
        // The last supported sixth, not the heel on a kicktail, determines
        // how far the ball can rotate down. A missing sample is outside the deck.
        if (j>=10 && std::isfinite(gap)) clearance=std::min(clearance,gap/u);
    }
    if (std::isfinite(seat+clearance) && clearance>0.f && std::fabs(seat)<.024f) {
        const auto fade=[](float v) { v=std::clamp(v,0.f,1.f); return v*v*(3.f-2.f*v); };
        const float support=fade((.024f-std::fabs(seat))/.014f)*fade((.040f-clearance)/.020f);
        return -clearance*support;
    }
    return depth;
}

// Rigid rotation of the foot around the ankle. Ankle, calf, pelvis and
// opposite leg keep their authored positions. Rotate toe descendants too.
float toe_pitch(const ContactFit::Foot& f, const float up[3], float rise) {
    const float* pivot=&g_s.rtr[3*f.ankle];
    float v[3];
    for (int k=0;k<3;++k) v[k]=g_s.rtr[3*f.toe+k]-pivot[k];
    float axis[3]={v[1]*up[2]-v[2]*up[1],v[2]*up[0]-v[0]*up[2],v[0]*up[1]-v[1]*up[0]};
    const float span=std::hypot(axis[0],axis[1],axis[2]);
    if (!(span>.015f && std::isfinite(rise) && std::fabs(rise)>.00001f)) return 0;
    for (auto& x:axis) x/=span;
    const float h=v[0]*up[0]+v[1]*up[1]+v[2]*up[2];
    const float angle=std::clamp(std::asin(std::clamp((h+rise)/std::hypot(span,h),-1.f,1.f))
                                 -std::atan2(h,span),-.14f,.14f);
    float dq[4],inv[4];
    qaxis(axis,angle,dq);
    qconj(dq,inv);
    const auto turn=[&](int i) {
        float* q=&g_s.rq[4*i];
        float rotated[4];
        qmul(dq,q,rotated);
        qnorm(rotated);
        std::copy_n(rotated,4,q);
    };
    turn(f.ankle);
    for (int i:f.toes) {
        if (!g_s.rok[i]) continue;
        turn(i);
        float* p=&g_s.rtr[3*i];
        float vec[4]={p[0]-pivot[0],p[1]-pivot[1],p[2]-pivot[2],0},tmp[4],out[4];
        qmul(dq,vec,tmp);
        qmul(tmp,inv,out);
        for (int k=0;k<3;++k) p[k]=pivot[k]+out[k];
    }
    return angle;
}

// A planted heel can straddle the curve even when the ankle and toe centre
// both clear it. Sample the loaded patch in the actual tilted sole plane.
// The kick changes slope quickly near the mounting holes; use its 10 mm
// longitudinal samples only for this check, keeping the flat stance intact.
float kick_height(float x,float z) {
    const float h=grip_height(x,z);
    if (!std::isfinite(h) || std::fabs(z)<.25f) return h;
    constexpr float back[]={14.24f,13.70f,13.17f,12.63f,12.11f,11.61f,11.49f,12.24f,14.02f,16.41f,18.80f,21.21f,23.65f,26.09f,28.54f,30.99f,33.42f,35.84f,38.27f,40.69f,40.68f};
    constexpr float front[]={14.07f,13.74f,13.41f,13.09f,13.34f,13.60f,13.86f,15.45f,17.61f,20.08f,22.55f,24.80f,26.94f,29.08f,31.24f,33.40f,35.57f,37.74f,39.90f,42.03f,42.68f};
    const auto* mm=z<0?back:front;
    const float u=std::max(0.f,(std::fabs(z)-.25f)*100.f);
    const int i=static_cast<int>(u);
    return .001f*(mm[i]+(u-i)*(mm[i+1]-mm[i]));
}

float heel_intersection(const ContactFit::Foot& f, const board::GripFrame& g, const skel::Entity& ent,
                        const float a[3], const float b[3]) {
    const float size=active_size;
    const LegVec ankle{a[0]/size,a[1]/size,a[2]/size};
    const LegVec ball{b[0]/size,b[1]/size,b[2]/size};
    const float heel=ankle.y-f.height/size-kick_height(ankle.x,ankle.z);
    const float fore=ball.y-f.ball/size-kick_height(ball.x,ball.z);
    const float z=std::fabs(ankle.z);
    if (!(z>.277f && z<.410f && std::fabs(heel)<.017f && std::fabs(fore)<.014f)) return 0.f;

    // Transform the bind lateral axis through this frame's ankle. A cross
    // product with board up alone would incorrectly assume zero foot roll.
    float inv[4],tmp[4],rot[4],axis[4]={f.axis[0],f.axis[1],f.axis[2],0.f};
    const auto* q=&g_s.rq[4*f.ankle];
    qconj(q,inv);
    qmul(q,axis,tmp);
    qmul(tmp,inv,rot);
    float v[3]{};
    for (int j=0;j<3;++j) {
        const auto dir=g.axis[j];
        for (int k=0;k<3;++k)
            v[j]+=rot[k]*ent.scale[k]*(dir.x*ent.r[k][0]+dir.y*ent.r[k][1]+dir.z*ent.r[k][2]);
    }
    const auto delta=ball-ankle;
    if (!(delta.length()>.025f)) return 0.f;
    const auto chord=delta*(1.f/delta.length());
    LegVec side{v[0],v[1],v[2]};
    side=side-chord*side.dot(chord);
    if (!(side.length()>.1f)) return 0.f;
    side=side*(1.f/side.length());
    const auto normal=chord.cross(side)*std::cos(f.bind_pitch)-chord*std::sin(f.bind_pitch);
    if (!(normal.y>.87f)) return 0.f;
    const float reach=f.reach/size;
    const auto centre=ankle-normal*(f.height/size)+side.cross(normal)*(.04f*reach);
    float depth=0.f;
    for (float j:{-.27f,0.f,.27f}) {
        const auto p=centre+side*(reach*j);
        const float h=kick_height(p.x,p.z);
        if (std::isfinite(h)) depth=std::max(depth,h-p.y);
    }
    const auto ramp=[](float x){x=std::clamp(x,0.f,1.f);return x*x*(3.f-2.f*x);};
    const float weight=ramp((z-.277f)/.042f)*ramp((.410f-z)/.033f)*
                       ramp((.017f-std::fabs(heel))/.009f)*ramp((.014f-std::fabs(fore))/.008f);
    return size*weight*std::clamp(depth-.00045f,0.f,std::min(.006f,.05f*reach));
}

void apply_grip(const TickIn& in, const skel::Entity& ent) {
    board::GripFrame g{};
    if (!contact.compatible || !board::grip_frame(in.ride,g)) return;
    static ULONGLONG poll=0, next=0;
    static float gain=0;
    const auto now=GetTickCount64();
    if (now>=poll) {
        poll=now+1000;
        gain=.01f*std::clamp(ini_int("pose_toe_percent",85),0,125);
    }
    const auto local=[&](int bone,float out[3]) {
        float p[3];
        skel::to_world(ent,&g_s.rtr[3*bone],p);
        for (int k=0;k<3;++k) {
            const auto v=g.axis[k];
            out[k]=(p[0]-g.centre.x)*v.x+(p[1]-g.centre.y)*v.y+(p[2]-g.centre.z)*v.z;
        }
    };
    // Gradient of grip height in model space, including entity scale.
    float up[3];
    const auto n=g.axis[1];
    for (int k=0;k<3;++k)
        up[k]=(n.x*ent.r[k][0]+n.y*ent.r[k][1]+n.z*ent.r[k][2])*ent.scale[k];
    const float scale=std::hypot(up[0],up[1],up[2]);
    if (!(scale>.1f)) return;
    for (auto& x:up) x/=scale;
    float seated[2]{}, lateral[2]{}, depth[2]{}, angle[2]{}, raised[2]{}, heelGap[2]{}, toeGap[2]{};
    for (int i=0;i<2;++i) {
        const auto& f=contact.foot[i];
        if (!g_s.rok[f.ankle] || !g_s.rok[f.toe]) continue;
        float a[3],b[3];
        local(f.ankle,a);
        local(f.toe,b);
        float aa[3],bb[3];
        for (int k=0;k<3;++k) { aa[k]=a[k]/active_size; bb[k]=b[k]/active_size; }
        const bool protectedShoe=contact.platform || (contact.strapped && !contact.measured);
        const float move=protectedShoe ? 0.f : heelward(aa,bb,f,active_size,leg_scale);
        if (std::fabs(move)>.00005f) {
            // Invert the entity transform for displacement (not a normal).
            const auto v=g.axis[0];
            float dir[3]{};
            for (int k=0;k<3;++k) {
                if (!(std::fabs(ent.scale[k])>.01f)) return;
                dir[k]=(v.x*ent.r[k][0]+v.y*ent.r[k][1]+v.z*ent.r[k][2])/ent.scale[k];
            }
            const float old=a[0];
            shift_ankle(f,LegVec{dir[0],dir[1],dir[2]}*(active_size*move));
            local(f.ankle,a);
            local(f.toe,b);
            lateral[i]=a[0]-old;
            for (int k=0;k<3;++k) { aa[k]=a[k]/active_size; bb[k]=b[k]/active_size; }
        }
        depth[i]=active_size*toe_depth(aa,bb,f.height/active_size,f.ball/active_size);
        // A short foot can be flat. Classify shoes by support geometry;
        // never use foot length alone to lock pitch or the lateral solve.
        if (!protectedShoe && f.pitch==0.f && f.height<=.90f*f.reach && f.ball<=.54f*f.reach) {
            const float limit=.14f*f.reach;
            float rise=gain*std::clamp(depth[i],-limit,limit);
            // The asymmetrical Kyle rig has a boot on the right, a bare
            // foot on the left. The right toe pad is still buried at 85%.
            // Close only its remaining contact error without lifting the heel.
            if (i==1 && contact.model==0x4C602B0FD4B9212BULL && gain>0.f && depth[i]>0.f) {
                // In the opposite stance the boot rests on the kick. Its
                // 50 mm interpolation error can exceed the remaining gap.
                const float seat=aa[1]-f.height/active_size-kick_height(aa[0],aa[2]);
                const float gap=b[1]-f.ball-active_size*kick_height(bb[0],bb[2]);
                if (std::fabs(seat)<.014f && gap<0.f) {
                    const float support=std::clamp((.014f-std::fabs(seat))/.006f,0.f,1.f);
                    const float residual=std::clamp(-gap+.0015f-rise,0.f,.006f);
                    rise+=support*std::min(1.f,gain/.85f)*residual;
                }
            }
            if (std::fabs(rise)>.0001f) {
                angle[i]=toe_pitch(f,up,rise/scale);
                const float old=b[1];
                local(f.toe,b);
                raised[i]=b[1]-old;
            }
            // Lift only the intersecting heel, pivoting around the planted
            // forefoot. Compensate for the *actual* IK travel on straight legs.
            const float lift=heel_intersection(f,g,ent,a,b)*std::min(gain/.85f,1.f);
            if (lift>.0001f) {
                const float before=a[1];
                const auto n=g.axis[1];
                float dir[3]{};
                for (int k=0;k<3;++k) {
                    if (!(std::fabs(ent.scale[k])>.01f)) return;
                    dir[k]=(n.x*ent.r[k][0]+n.y*ent.r[k][1]+n.z*ent.r[k][2])/ent.scale[k];
                }
                shift_ankle(f,LegVec{dir[0],dir[1],dir[2]}*lift);
                local(f.ankle,a);
                seated[i]=a[1]-before;
                if (seated[i]>.00003f) {
                    angle[i]+=toe_pitch(f,up,-seated[i]/scale);
                    local(f.toe,b);
                }
            }
        }
        // Signed clearances at the two markers; an overhanging marker has no grip underneath.
        heelGap[i]=a[1]-f.height-active_size*kick_height(a[0]/active_size,a[2]/active_size);
        toeGap[i]=b[1]-f.ball-active_size*kick_height(b[0]/active_size,b[2]/active_size);
    }
    if (now>=next) {
        next=now+1200;
        PLOG("pose: toes 0x%016llX depth %.1f/%.1f mm, gain %.0f%%, pitch %.2f/%.2f deg, rise %.1f/%.1f mm, heel/toe gap L %.1f/%.1f R %.1f/%.1f mm, across %.1f/%.1f mm, heel lift %.1f/%.1f mm",
             static_cast<unsigned long long>(contact.model),1000*depth[0],1000*depth[1],gain*100,
             angle[0]*180/kPi,angle[1]*180/kPi,raised[0]*1000,raised[1]*1000,
             1000*heelGap[0],1000*toeGap[0],1000*heelGap[1],1000*toeGap[1],lateral[0]*1000,lateral[1]*1000,seated[0]*1000,seated[1]*1000);
    }
}
