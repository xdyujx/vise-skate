// Rigid visual meshes: base plates follow the deck, wheels follow each hanger.
// Read authored truck motion relative to the runtime entity, then use the
// existing visual deck placement (including replay interpolation) as parent.
namespace {
#include "truck_bind.inl"
M3 transpose(const M3&);
struct AxlePart {
    uint64_t key;
    SpawnJob job{};
    vise::NativeHandle h{};
    bool requested = false;
    float scale=1.f;
};
struct Articulated {
    AxlePart parts[3] = {{kModel0}, {kModel1}, {kModel2}};
    bool enabled=false, shown=false, failed=false;
    HMODULE module=nullptr;
    SvGetBoardPoseFn read=nullptr;
    ULONGLONG retry=0, report=0, since=0;
    float peak=0;
};
Articulated trucks;
bool truck_model(uint64_t op, uint64_t key) {
    vise::NativeCall c;
    c.push_u64(key);
    return nat(op,c,"truck model") && c.return_bool(0);
}
void truck_request(uint64_t op, uint64_t key) {
    vise::NativeCall c;
    c.push_u64(key);
    nat(op,c,"truck streaming");
}
bool truck_owns(const vise::NativeHandle& h) {
    for(const auto& part:trucks.parts)
        if(part.h.valid() && part.h.hi==h.hi && part.h.lo==h.lo) return true;
    return false;
}
void truck_visible(bool on) {
    State& s=S();
    if(trucks.shown==on) return;
    if(s.st==St::live && s.ent.valid() && !s.hidden && exists(s.ent)) set_visible(s.ent,!on);
    for(auto& part:trucks.parts)
        if(part.h.valid() && exists(part.h)) set_visible(part.h,on);
    trucks.shown=on;
    BLOGI("truck rig: %s",on?"articulated":"single mesh");
}
void truck_release() {
    truck_visible(false);
    for(auto& part:trucks.parts) {
        if(part.h.valid()){
            if(exists(part.h) && ent_model(part.h)==part.key) delete_entity(part.h,"truck rig release");
            part.h={};
        }
        if(part.requested && !part.job.pinned){
            truck_request(nh::SET_MODEL_AS_NO_LONGER_NEEDED,part.key);
            part.requested=false;
        }
    }
    trucks.since=0;
}
bool truck_ready(ULONGLONG now) {
    if(!trucks.since)trucks.since=now;
    for(auto& part:trucks.parts){
        if(part.h.valid() && (!exists(part.h) || ent_model(part.h)!=part.key)) {part.h={};truck_visible(false);}
        if(part.h.valid())continue;
        if(part.job.pinned || now<trucks.retry)return false;
        if(now-trucks.since>15000) {
            BLOGW("truck rig: timed out waiting for %016llx, keeping complete board",part.key);
            trucks.failed=true;
            return false;
        }
        if(!part.requested){
            if(!truck_model(nh::IS_MODEL_VALID,part.key)){
                trucks.retry=now+300;
                return false;
            }
            truck_request(nh::REQUEST_MODEL,part.key);
            part.requested=true;
        }
        if(!truck_model(nh::HAS_MODEL_LOADED,part.key))return false;
        const char* why="";
        // Spawn hidden from the camera until all three handles are ready.
        auto start=S().target;start.z-=3.f;
        if(!spawn_submit(part.key,start,part.job,why)){
            trucks.retry=now+200;
            if(why && std::strncmp(why,"no_",3)) {
                BLOGW("truck rig: %s",why);
                trucks.failed=true;
            }
        }
        return false;
    }
    trucks.since=0;
    return true;
}
void truck_poll() {
    for(auto& part:trucks.parts)if(part.job.pinned) {
        const char* why="";
        vise::NativeHandle h{};
        auto state=spawn_poll(part.job,h,why);
        if(state==SpawnRes::pending)continue;
        if(state!=SpawnRes::done || !exists(h) || ent_model(h)!=part.key){
            trucks.failed=true;
            BLOGW("truck rig: create failed %016llx %s",part.key,why?why:"");
            continue;
        }
        part.h=h;
        part.scale=1.f;
        set_visible(h,false);
        ent_set(nh::SET_ENTITY_AS_MISSION_ENTITY,h,{true,true},"truck owner");
        ent_set(nh::SET_ENTITY_COLLISION,h,{false,false,false},"truck collision");
        ent_set(nh::FREEZE_ENTITY_POSITION,h,{true},"truck freeze");
        BLOGI("truck rig: loaded %016llx",part.key);
    }
}
M3 truck_basis(const float* p){
    M3 m{};
    for(int i=0;i<3;i++)for(int j=0;j<3;j++)m.m[i][j]=p[j*4+i];
    return m;
}
bool truck_render(const SvBoardPose& pose,ULONGLONG now){
    State& s=S();
    const float scale=prop_size();
    for(auto& part:trucks.parts) {
        if(std::fabs(part.scale-scale)>.0005f){
            if(!size_prop(part.h,scale)) return false;
            part.scale=scale;
            BLOGI("rider fit: prop %016llx scaled %.4fx",part.key,scale);
        }
    }
    M3 parent{};
    std::memcpy(parent.m,s.target_w,sizeof(parent.m));
    auto rootInv=transpose(truck_basis(pose.entity));
    const M3 toLocal=mul(transpose(kModelToBoard),rootInv);
    vise::Vec3 t[3]{s.target},r[3]{s.target_rot};
    float degrees[2]{};
    for(int i=1;i<=2;++i){
        const auto& pivot=i==1?kPivot1:kPivot2;
        const auto& inverse=i==1?kInv1:kInv2;
        const M3 local=mul(mul(toLocal,truck_basis(pose.world[i])),mul(kModelToBoard,inverse));
        const float cosine=(local.m[0][0]+local.m[1][1]+local.m[2][2]-1.f)*.5f;
        if(!std::isfinite(cosine) || cosine<0.25f || cosine>1.01f)return false;
        degrees[i-1]=std::acos(std::clamp(cosine,-1.f,1.f))*57.29578f;
        trucks.peak=std::max(trucks.peak,degrees[i-1]);
        // Keep the pivot bolted to the board. The visual rotation comes
        // from the physical joint, independent of input and vehicle speed.
        auto a=apply(parent,pivot);
        t[i]={s.target.x+scale*a.x,s.target.y+scale*a.y,s.target.z+scale*a.z};
        r[i]=euler_yxz(mul(parent,local));
        if(!finite(t[i])||!finite(r[i]))return false;
    }
    for(int i=0;i<3;i++) place_entity(trucks.parts[i].h,t[i],r[i]);
    if(now>=trucks.report){
        trucks.report=now+1500;
        float lengths[3]{};
        for(int i=0;i<3;i++) {
            const auto h=trucks.parts[i].h;
            lengths[i]=dist(ent_coords(h),ent_offset(h,{1.f,0.f,0.f}));
        }
        BLOGI("rider fit: %.4fx deck/front/rear axes %.3f/%.3f/%.3f pivot spacing %.1f mm",
              scale,lengths[0],lengths[1],lengths[2],dist(t[1],t[2])*1000.f);
        BLOGI("truck rig: frame %llu front %.2f rear %.2f peak %.2f deg",pose.tick,degrees[0],degrees[1],trucks.peak);
        trucks.peak=0;
    }
    return true;
}
void truck_tick(const SvOutput* out,HMODULE mod,const void* rt){
    if(!trucks.enabled)return;
    truck_poll();
    State& s=S();
    if(trucks.failed || s.st!=St::live || s.cur!=0 || s.want!=Mode::ride){
        truck_release();
        return;
    }
    if(!out || !rt || !mod || !s.have_target || s.hidden || s.attached ||
        s.carry!=State::Carry::none || (s.life_ok && s.possession!=0)){
        truck_visible(false);
        return;
    }
    if(trucks.module!=mod){
        trucks.module=mod;
        trucks.read=reinterpret_cast<SvGetBoardPoseFn>(GetProcAddress(mod,"sv_get_board_pose"));
    }
    const auto now=GetTickCount64();
    SvBoardPose pose{};pose.size=sizeof(pose);
    const bool ready=trucks.read && trucks.read(rt,&pose) && pose.bone_count==7 &&
                     truck_ready(now) && truck_render(pose,now);
    truck_visible(ready);
}
} // namespace
