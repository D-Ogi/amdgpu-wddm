// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Local coordinates in metres. The nose points down Z.
namespace vehicle {
struct Shape {
    const char* name;
    float halfWidth, belt, height, clearance;
    float axle, radius, front, rear;
    float windshield, roofStart, roofEnd, rearGlass, roofWidth;
    bool fourDoors;
    bool gt=false;
};

constexpr Shape shapes[] = {
    {"coupe",   1.015f,.81f,1.31f,.134f,1.36f,.345f,2.29f,2.28f, -.96f,-.21f,.54f,1.81f,.628f,false,true},
    {"classic",  .978f,.86f,1.37f,.166f,1.42f,.350f,2.53f,2.49f, -.74f,-.16f,.81f,1.62f,.686f,false},
    {"sedan",    .920f,.90f,1.48f,.159f,1.43f,.338f,2.36f,2.39f,-1.16f,-.46f,.81f,1.62f,.685f,true},
    {"suv",      .988f,1.02f,1.77f,.225f,1.45f,.393f,2.36f,2.35f,-1.21f,-.55f,1.56f,2.14f,.753f,true},
    {"van",     1.006f,1.04f,2.07f,.208f,1.64f,.375f,2.59f,2.63f,-1.78f,-1.21f,2.13f,2.53f,.835f,true}
};
enum Part : unsigned { Panels, Glass, Trim, Lamps, Tyres, Rims, Count };
struct Breakdown { unsigned triangles[Count]{}; };

static float Ramp(float a,float b,float z) {
    float x=std::clamp((z-a)/(b-a),0.f,1.f);
    return x*x*(3.f-2.f*x);
}
static float Square(float x) { return x*x; }
static float HalfWidth(const Shape& s,float z) {
    float f=std::exp(-Square((std::abs(z)-s.axle)/.53f));
    return (s.halfWidth+(s.gt?.065f*std::exp(-Square((z-s.axle)/.62f)):0.f))*(.936f+.064f*f-.096f*Ramp(-s.axle-.25f,-s.front,z)
                                       -.039f*Ramp(s.axle+.31f,s.rear,z));
}
static float Deck(const Shape& s,float z) {
    return s.belt+.036f*std::exp(-Square((std::abs(z)-s.axle)/.47f))
           -.215f*Ramp(-s.axle-.1f,-s.front-.12f,z)+.04f*Ramp(0,s.rear,z);
}
static float Canopy(const Shape& s,float z) {
    return Ramp(s.windshield,s.roofStart,z)*Ramp(s.rearGlass,s.roofEnd,z);
}
static Float3 Side(const Shape& s,float sign,float z,float y) {
    float t=std::clamp((y-s.clearance)/(Deck(s,z)-s.clearance),0.f,1.f);
    float x=HalfWidth(s,z) - .037f*Square(1.f-t) - .023f*Square(t)
           +.017f*std::exp(-Square((t-.75f)/.09f))
           -.023f*std::exp(-Square((t-.30f)/.17f)-Square(z/.93f));
    if(s.gt) {
        float dy=std::max(0.f,y-s.radius);
        float distance=std::hypot(std::abs(z)-s.axle,dy)-s.radius-.047f;
        x+=.012f*Ramp(.078f,.0f,distance);
    }
    return {sign*x,y,z};
}
static Float3 Top(const Shape& s,float sign,float z,float u) {
    // Match the shoulder and transition to the shallow crown of the roof.
    float cab=Canopy(s,z), deck=Deck(s,z);
    float half=HalfWidth(s,z)-.023f;
    float shoulder=half*.885f;
    float top=shoulder+(s.roofWidth-shoulder)*cab;
    float rise=s.height-deck-.064f;
    auto cheek=[&](float t) {
        float x=half+(top-half)*(.5f*t+.5f*t*t);
        return Float3{sign*x,deck+.040f*(2*t-t*t)+rise*cab*t,z};
    };
    auto crown=[&](float t) {
        return Float3{sign*top*(1.f-t),deck+.040f+rise*cab+.024f*t*(2-t),z};
    };
    if (u<=.46f) return cheek(2*u);
    if (u>=.54f) return crown(2*u-1);
    // Round the painted strip between the side window and roof.
    float t=(u-.46f)/.08f;
    return Add3(Mul3(cheek(.92f),Square(1-t)),
                Add3(Mul3(crown(0),2*t*(1-t)),Mul3(crown(.08f),t*t)));
}

// Emit each material as a separate patch. Differentiate on the shared
// sampling grid to avoid a flat normal per triangle.
struct Builder {
    SceneGeometry& scene;
    MeshSlice& slice;
    Breakdown& costs;
    template<class P>
    void Patch(Part part,float tag,unsigned nu,unsigned nv,Float3 out,P point) {
        const auto first=uint32_t(scene.vertices.size());
        const auto base=first-uint32_t(slice.vertexOffset);
        const auto stride=nu+1;
        for(unsigned j=0;j<=nv;j++)for(unsigned i=0;i<=nu;i++)
            scene.vertices.push_back({point(float(i)/nu,float(j)/nv),{},{float(i)/nu,tag}});
        auto at=[&](unsigned i,unsigned j){return scene.vertices[first+j*stride+i].pos;};
        auto normal=[&](unsigned i,unsigned j) {
            Float3 du=Sub3(at(std::min(i+1,nu),j),at(i?i-1:0,j));
            Float3 dv=Sub3(at(i,std::min(j+1,nv)),at(i,j?j-1:0));
            return Norm3(Cross3(du,dv));
        };
        bool flip=Dot3(normal(nu/2,nv/2),out)<0.f;
        for(unsigned j=0;j<=nv;j++)for(unsigned i=0;i<=nu;i++) {
            auto k=j*stride+i;
            scene.vertices[first+k].normal=Mul3(normal(i,j),flip?-1.f:1.f);
            if(i==nu||j==nv)continue;
            uint32_t a=base+k,b=a+1,c=a+stride,d=c+1;
            if(flip)std::swap(b,c);
            scene.indices.insert(scene.indices.end(),{a,b,d,a,d,c});
        }
        costs.triangles[part]+=2*nu*nv;
    }
    // The local patch spacing changes at arches and window frames.
    // Evaluate the parent surface on both sides of each vertex.
    template<class P>
    void Smooth(size_t first,P normal) {
        for(size_t j=first;j<scene.vertices.size();++j) {
            auto& v=scene.vertices[j];
            Float3 n=normal(v.pos);
            if(Dot3(n,v.normal)<0.f)n=Mul3(n,-1.f);
            v.normal=Norm3(n);
        }
    }
    void Tube(Part part,float tag,std::vector<Float3> pts,float r,unsigned sides) {
        size_t before=scene.indices.size();
        std::vector<float> radii(pts.size(),r);
        AppendSweptTube(scene.vertices,scene.indices,slice.vertexOffset,pts,radii,sides,tag);
        costs.triangles[part]+=unsigned((scene.indices.size()-before)/3);
    }
};
static void Wheel(Builder& b,const Shape& s,float sign,float axle,unsigned q) {
    unsigned arcs=12*q, rings=4*q;
    float centre=s.halfWidth-.145f+(s.gt&&axle>0?.054f:0.f), width=.116f;
    float bead=s.radius*.745f;
    auto radial=[&](float a,float r,float w) {
        return Float3{sign*(centre+w),s.radius+r*std::sin(a),axle+r*std::cos(a)};
    };
    b.Patch(Tyres,.44f,arcs,rings,{0,0,1},[&](float u,float v) {
        float a=v*2*kPi;
        return radial(u*2*kPi,bead+(s.radius-bead)*(.5f+.5f*std::cos(a)),width*std::sin(a));
    });
    b.Patch(Rims,.62f,arcs,1,{sign,0,0},[&](float u,float v){
        return radial(2*kPi*u,.008f+bead*v,width-.048f);
    });
    if(q==1)return;
    std::vector<Float3> lip;
    for(unsigned i=0;i<=arcs;i++)lip.push_back(radial(2*kPi*i/arcs,bead+.011f,width-.009f));
    b.Tube(Rims,.66f,lip,.014f,6);
    for(unsigned i=0;i<10;i++) {
        float a=2*kPi*i/10;
        b.Tube(Rims,.66f,{radial(a,.034f,width-.026f),radial(a+.12f,bead*.7f,width-.01f),
                            radial(a+.15f,bead,width-.009f)},.014f,5);
    }
    b.Tube(Rims,.66f,{radial(0,0,width-.05f),radial(0,0,width-.014f)},.054f,12);
}

// Shape the overhangs as a unit so the lamps, seams and inserts follow
// the metal. The displacement is zero throughout both tyre envelopes.
static Float3 Contour(Float3 p) {
    float z=std::abs(p.z);
    float rear=p.z>0.f?1.f:-1.f;
    float t=Ramp(1.775f,2.29f,z);
    float shoulder=Ramp(.50f,.94f,p.y);
    float bumper=std::exp(-Square((p.y-.34f)/.145f));
    float lower=Ramp(.305f,.115f,p.y);
    float arch=Ramp(.06f,.93f,p.z)*Ramp(1.08f,.94f,p.z);
    p.x*=1.f-.055f*t*(.24f+.76f*shoulder);
    p.z+=rear*t*(.040f*bumper-.103f*shoulder-.042f*lower-.086f*Square(p.x));
    p.y+=Ramp(.37f,.125f,p.y)*(.032f*t+.044f*arch);
    return p;
}

// Follow a 100 mm circular arc across the rear corner. Project along
// the diagonal to keep the side and rear grids joined at the midpoint.
static void RoundTail(const Shape& s, Vertex& v) {
    auto& p=v.pos;
    const float r=.10f;
    if(v.uv.y!=.20f || p.z<s.rear-r || std::abs(p.x)<.72f)return;
    const float side=p.x>0?1.f:-1.f;
    float dx=std::abs(p.x)-Side(s,1,s.rear,p.y).x;
    float dz=p.z-s.rear;
    float d=dx-dz;
    if(std::abs(d)>=r)return;
    float fillet=Ramp(Deck(s,s.rear)+.028f,Deck(s,s.rear)-.045f,p.y);
    float span=std::sqrt(2*r*r-d*d);
    float inset=fillet*(r-.5f*(std::abs(d)+span))*Ramp(-r,0.f,std::max(dx,dz));
    p.x-=side*inset;
    p.z-=inset;
    auto& n=v.normal;
    if(v.uv.y==.20f && std::abs(n.y)<.8f) {
        float t=fillet*Ramp(r,.0f,std::abs(d));
        auto arc=Norm3({side*(span+d),0,span-d});
        n=Norm3(Add3(Mul3(n,1-t),Mul3(arc,t)));
    }
}

static void FinishGT(Builder& b,const Shape& s,unsigned q) {
    auto& scene=b.scene;
    for(size_t j=b.slice.vertexOffset;j<scene.vertices.size();++j) {
        auto& v=scene.vertices[j];
        RoundTail(s,v);
        Float3 p=v.pos;
        auto tangent=[&](Float3 d) {
            return Mul3(Sub3(Contour(Add3(p,d)),Contour(Sub3(p,d))),500.f);
        };
        auto x=tangent({.001f,0,0}),y=tangent({0,.001f,0}),z=tangent({0,0,.001f});
        v.normal=Norm3(Add3(Mul3(Cross3(y,z),v.normal.x),
                   Add3(Mul3(Cross3(z,x),v.normal.y),Mul3(Cross3(x,y),v.normal.z))));
        v.pos=Contour(p);
    }
    // Cambered wing with tapered end plates and paired stays.
    b.Patch(Trim,.48f,6*q,6*q,{0,-1,0},[&](float u,float v) {
        float a=2*kPi*v,x=2*u-1;
        return Float3{.945f*x,1.103f+.026f*std::sin(a)+.018f*std::cos(a)+.027f*x*x,
                      2.003f+.164f*std::cos(a)+.041f*x*x};
    });
    for(float side:{-1.f,1.f}){
        b.Patch(Trim,.48f,4,3,{side,0,0},[&](float u,float v) {
            return Float3{side*.944f,1.037f+.149f*v+.038f*u,1.865f+.372f*u+.048f*v};
        });
        b.Tube(Trim,.48f,{{side*.43f,.836f,1.832f},{side*.43f,1.014f,1.953f},
                             {side*.43f,1.104f,1.986f}},.026f,8);
    }
}

static MeshSlice Build(SceneGeometry& scene,const Shape& s,unsigned q,Breakdown& costs) {
    MeshSlice mesh{};
    mesh.meshType=4;
    mesh.vertexOffset=int32_t(scene.vertices.size());
    mesh.indexOffset=uint32_t(scene.indices.size());
    costs={};
    Builder b{scene,mesh,costs};
    for(float side:{-1.f,1.f}) {
        const Float3 out{side,0,0};
        const float gap=s.radius+.047f;
        auto panel=[&](float a,float z,bool opening) {
            const auto first=scene.vertices.size();
            b.Patch(Panels,.20f,(opening?10:6)*q,3*q,out,[&](float u,float v){
                float k=opening?.5f-.5f*std::cos(kPi*u):u;
                float p=a+(z-a)*k;
                float y=opening?s.radius+gap*std::sin(kPi*u):s.clearance;
                return Side(s,side,p,y+(Deck(s,p)-y)*v);
            });
            b.Smooth(first,[&](Float3 p){
                constexpr float dz=.002f;
                auto u=Sub3(Side(s,side,p.z+dz,p.y),Side(s,side,p.z-dz,p.y));
                auto v=Sub3(Side(s,side,p.z,p.y+dz),Side(s,side,p.z,p.y-dz));
                return Cross3(Norm3(u),Norm3(v));
            });
        };
        panel(-s.front,-s.axle-gap,false);
        panel(-s.axle+gap,s.axle-gap,false);
        panel(s.axle+gap,s.rear,false);
        for(float axle:{-s.axle,s.axle}) {
            panel(axle-gap,axle+gap,true);
            // The dark liner sits behind the inner tyre face. Continue it
            // below the wheel centre without covering the road.
            b.Patch(Trim,.56f,10*q,2, out,[&](float u,float v) {
                float a=kPi*u;
                return Float3{side*(s.halfWidth-.30f),
                    s.clearance+v*(s.radius-s.clearance+(gap+.024f)*std::sin(a)),
                    axle-(gap+.025f)*std::cos(a)};
            });
            // Close the arch against its liner, including both vertical
            // returns that are visible from a rear three-quarter view.
            auto lining=[&](float z,float y,float depth) {
                auto p=Side(s,side,z,y);
                p.x+=depth*(side*(s.halfWidth-.30f)-p.x);
                return p;
            };
            b.Patch(Trim,.56f,10*q,1,{0,-1,0},[&](float u,float v) {
                return lining(axle-gap*std::cos(kPi*u),s.radius+gap*std::sin(kPi*u),v);
            });
            for(float end:{-1.f,1.f})
                b.Patch(Trim,.56f,3,1,{0,0,-end},[&](float u,float v){
                    return lining(axle+end*gap,s.clearance+(s.radius-s.clearance)*u,v);
                });
            Wheel(b,s,side,axle,q);
            if(q>1 && !s.gt) {
                std::vector<Float3> lip;
                for(unsigned j=0;j<=10*q;j++){
                    float a=kPi*j/(10*q);
                    lip.push_back(Side(s,side,axle-gap*std::cos(a),s.radius+gap*std::sin(a)));
                }
                b.Tube(Panels,.20f,lip,.014f,6);
            }
        }
        // Split the roof along the actual glass edges. Side glass
        // covers the rising cheek, screens cover the central span.
        float a=s.windshield,c=s.roofStart,d=s.roofEnd,e=s.rearGlass;
        const float posts[]={-s.front,a,a+.17f,c-.07f,c+.03f,d-.05f,d+.06f,e-.12f,e,s.rear};
        for(unsigned j=0;j<9;j++) {
            float lo=posts[j],hi=posts[j+1];
            auto surface=[&](float l,float h,bool glass) {
                const auto first=scene.vertices.size();
                b.Patch(glass?Glass:Panels,glass?.54f:.20f,4*q,2*q,
                        l<.5f?Float3{side*.6f,1,0}:Float3{0,1,0},[&](float u,float v) {
                    return Top(s,side,lo+(hi-lo)*u,l+(h-l)*v);
                });
                unsigned index=0;
                b.Smooth(first,[&](Float3 p){
                    constexpr float dz=.002f;
                    float t=l+(h-l)*(index++/(4*q+1))/float(2*q);
                    auto u=Sub3(Top(s,side,p.z+dz,t),Top(s,side,p.z-dz,t));
                    auto v=Sub3(Top(s,side,p.z,std::min(1.f,t+dz)),Top(s,side,p.z,std::max(0.f,t-dz)));
                    return Cross3(Norm3(u),Norm3(v));
                });
            };
            surface(0,.085f,false);
            surface(.085f,.46f,j>=2&&j<=6);
            surface(.46f,.54f,false);
            surface(.54f,1,j==2||j==6);
        }
        if(q>1){
            auto pillar=[&](float z,float width) {
                b.Patch(Trim,.48f,1,6,out,[&](float u,float v){
                    auto p=Top(s,side,z+width*(u-.5f)+.058f*v,.076f+.39f*v);
                    p.x+=side*.009f;
                    return p;
                });
            };
            pillar(c+.30f*(d-c),s.fourDoors?.094f:.059f);
            if(s.fourDoors)pillar(c+.81f*(d-c),.073f);
            std::vector<Float3> sill;
            for(unsigned j=0;j<=32;j++){
                float z=a+.17f+(e-a-.29f)*j/32.f;
                sill.push_back(Top(s,side,z,.085f));
            }
            b.Tube(Trim,.48f,sill,.011f,5);
            b.Tube(Trim,.48f,{Side(s,side,-s.axle+gap,s.clearance+.054f),
                                  Side(s,side,0,s.clearance+.046f),
                                  Side(s,side,s.axle-gap,s.clearance+.054f)},.042f,7);
            float first=std::max(-s.axle+gap+.04f,a+.15f);
            float last=std::min(s.axle-gap-.045f,e-.28f);
            float split=.5f*(first+last);
            for(float z:{first,split,last}){
                if(z==split && !s.fourDoors)continue;
                std::vector<Float3> seam;
                for(unsigned k=0;k<=10;k++) {
                    float v=k*.1f;
                    seam.push_back(Side(s,side,z+.036f*(1-v),s.clearance+.045f+v*(Deck(s,z)-s.clearance-.05f)));
                }
                b.Tube(Trim,.56f,seam,.004f,4);
                if(z!=first) {
                    float y=Deck(s,z)-.103f;
                    b.Tube(Trim,.48f,{Side(s,side,z-.19f,y),Side(s,side,z-.057f,y)},.018f,8);
                }
            }
            float mirror=first+.12f;
            Float3 mount=Side(s,side,mirror,Deck(s,mirror)-.01f);
            Float3 head=Add3(mount,{side*.165f,.071f,.031f});
            b.Tube(Trim,.48f,{mount,head},.023f,6);
            b.Tube(Trim,.48f,{Add3(head,{-side*.065f,0,0}),Add3(head,{side*.105f,0,0})},.053f,10);
        }
    }
    for(float end:{-1.f,1.f}) {
        const float z=end>0?s.rear:-s.front;
        Float3 out{0,0,end};
        float h=Deck(s,z);
        // Sample the perimeter on the same grid as the top patches.
        // Match the outline at the shoulder and carry a soft break over
        // the bumper. The additional crease frames the plate carrier.
        auto cap=[&](float x,float v) {
            float y=s.clearance+(h-s.clearance)*v;
            float nose=(1-x*x)*(.055f*std::sin(kPi*v)
                    -v*(1-v)*.10f*std::exp(-Square((v-.52f)/.14f))
                    +v*(1-v)*.10f*std::exp(-Square((v-.78f)/.11f)));
            return Float3{x*Side(s,1,z,y).x,y,z+end*nose};
        };
        for(float side:{-1.f,1.f}) {
            b.Patch(Panels,.20f,8*q,5*q,out,[&](float u,float v) {
                constexpr float edges[]={0,.085f,.46f,.54f,1};
                float f=4*u;
                unsigned i=std::min(unsigned(f),3u);
                auto p=Top(s,side,z,edges[i]+(edges[i+1]-edges[i])*(f-i));
                auto a=cap(p.x/Side(s,1,z,h).x,v);
                a.y+=(p.y-h)*v*v;
                return a;
            });
            if(q>1) {
                std::vector<Float3> seam;
                for(int i=0;i<=12;i++) {
                    float v=i/12.f;
                    auto p=cap(side*(.635f+.09f*v),.325f+.664f*v);
                    p.z+=end*.004f;
                    seam.push_back(p);
                }
                b.Tube(Trim,.56f,seam,.004f,5);
            }
        }
        for(float side:{-1.f,1.f}) {
            float level=h-.101f;
            float w=HalfWidth(s,z);
            for(unsigned k=0;k<2;k++){
                float gap=end>0?(s.fourDoors?.44f:0.f):.46f;
                std::vector<Float3> strip;
                for(unsigned i=0;i<=q*4;i++) {
                    float t=float(i)/(q*4);
                    float x=gap+(.90f-gap)*t;
                    strip.push_back({side*x*w,level+(.029f+.064f*float(s.height>1.6f))*t*t,z+end*(.038f*(1-x*x)+(end>0?.001f:-.009f)+.018f*k)});
                }
                b.Tube(Lamps,k?(end>0?.82f:.95f):.56f,strip,k?.016f:.025f,8);
            }
        }
        // Recesses for radiator air, plate carrier and lower valance.
        auto recess=[&](float cx,float extent,float bottom,float top,float taper,float tag,float height) {
            auto face=[&](float u,float v) {
                float x=cx+(2*u-1)*extent*(1.f-taper*v);
                float y=bottom+(top-bottom)*v;
                float fraction=std::clamp((y-s.clearance)/(h+.044f-s.clearance),0.f,1.f);
                float skin=end*(cap(x/(HalfWidth(s,z)-.024f),fraction).z-z);
                return Float3{x,y,z+end*(skin+height)};
            };
            b.Patch(Trim,tag,10,3,out,face);
            for(float edge:{0.f,1.f}){
                b.Patch(Trim,tag,3,1,{2*edge-1,0,0},[&](float v,float t){
                    auto p=face(edge,v);
                    p.z+=(z-p.z)*t;
                    return p;
                });
                b.Patch(Trim,tag,10,1,{0,2*edge-1,0},[&](float u,float t){
                    auto p=face(u,edge);
                    p.z+=(z-p.z)*t;
                    return p;
                });
            }
        };
        float low=s.clearance+.045f;
        recess(0,.82f,low,low+.132f,.13f,.48f,.020f);
        if(end>0) {
            recess(0,.235f,h-.35f,h-.206f,0,.56f,.011f);
            // The sloped tray joins the rear valance to the flat floor.
            b.Patch(Trim,.48f,10,5,{0,-1,0},[&](float u,float v) {
                return Float3{(2*u-1)*(.73f+.07f*v),s.clearance+.005f+.061f*v*v,z-.62f+.68f*v};
            });
            for(int j=-3;j<=3;j++) {
                float x=.133f*j;
                b.Patch(Trim,.56f,5,1,{1,0,0},[&](float u,float v){
                    return Float3{x,s.clearance+.039f+.076f*u*u-.041f*v,z-.38f+.444f*u};
                });
            }
            for(float side:{-1.f,1.f})for(float x:{.54f,.68f}){
                if(s.fourDoors && x<.6f)continue;
                float y=low+.062f;
                b.Tube(Trim,.66f,{{side*x,y,z+.016f},{side*x,y,z+.093f}},.063f,12);
                b.Patch(Trim,.56f,12,1,out,[&](float u,float v){
                    float radius=.004f+.050f*v;
                    return Float3{side*x+radius*std::cos(2*kPi*u),y+radius*std::sin(2*kPi*u),z+.087f};
                });
                std::vector<Float3> lip;
                for(int j=0;j<=16;j++)
                    lip.push_back({side*x+.058f*std::cos(kPi*j/8),y+.058f*std::sin(kPi*j/8),z+.093f});
                b.Tube(Trim,.66f,lip,.006f,5);
            }
        } else {
            recess(0,.415f,low+.043f,low+.19f,.17f,.56f,.027f);
            for(float side:{-1.f,1.f})
                recess(.615f*side,.112f,low+.048f,low+.16f,-.21f,.56f,.024f);
            for(int k=0;k<3;k++){
                float y=low+.064f+.036f*k;
                b.Tube(Trim,.48f,{{-.34f,y,z-.055f},{0,y,z-.063f},{.34f,y,z-.055f}},.009f,5);
            }
        }
        b.Tube(Trim,.48f,{{-.81f,s.clearance+.05f,z},{.81f,s.clearance+.05f,z}},.056f,8);
    }
    if(s.gt)FinishGT(b,s,q);
    mesh.indexCount=uint32_t(scene.indices.size())-mesh.indexOffset;
    return mesh;
}

// Use a shared vertex buffer and a contiguous index range for each pass.
static MeshSlice BuildHero(SceneGeometry& scene, MeshSlice& glass) {
    Breakdown counts{};
    auto body=Build(scene,shapes[0],4,counts);
    auto& indices=scene.indices;
    std::vector<uint32_t> windows;
    windows.reserve(counts.triangles[Glass]*3);
    size_t dst=body.indexOffset;
    for(size_t j=dst;j<indices.size();j+=3) {
        if(scene.vertices[body.vertexOffset+indices[j]].uv.y==.54f)
            windows.insert(windows.end(),indices.begin()+j,indices.begin()+j+3);
        else for(unsigned k=0;k<3;k++)indices[dst++]=indices[j+k];
    }
    body.indexCount=uint32_t(dst)-body.indexOffset;
    glass=body;
    glass.meshType=11;
    glass.indexOffset=uint32_t(dst);
    glass.indexCount=uint32_t(windows.size());
    std::copy(windows.begin(),windows.end(),indices.begin()+dst);
    return body;
}
} // namespace vehicle
