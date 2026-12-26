// Screen-space passes for the opt-in quality profile.

struct LocalLight {
    positionRange:vec4f, colorOuter:vec4f, directionInner:vec4f, shadow:vec4f,
}
struct Frame {
    vp: mat4x4f, inverseVP: mat4x4f, lightVP: array<mat4x4f,4>,
    eye: vec4f, forward: vec4f, light: vec4f, sun: vec4f, ambient: vec4f,
    splits: vec4f, texels: vec4f, bias: vec4f, shadow: vec4f, flags: vec4f,
    previousVP: mat4x4f, previousEye: vec4f, previousForward: vec4f, gi: vec4f,
    dirtyLo: vec4f, dirtyHi: vec4f, background: vec4f,
    lightInfo:vec4f, local:array<LocalLight,8>,
}
@group(0) @binding(0) var<uniform> f: Frame;
@group(0) @binding(1) var depth: texture_depth_2d;
@group(0) @binding(2) var normals: texture_2d<f32>;
@group(0) @binding(3) var base: texture_2d<f32>;
@group(0) @binding(4) var emission: texture_2d<f32>;
@group(0) @binding(5) var factors: texture_2d<f32>;
@group(0) @binding(6) var atlas: texture_depth_2d;
@group(0) @binding(7) var compare: sampler_comparison;
@group(0) @binding(8) var hdr: texture_2d<f32>;
@group(0) @binding(9) var specWeight: texture_2d<f32>;
@group(0) @binding(10) var specLight: texture_2d<f32>;
@group(0) @binding(11) var reflection: texture_2d<f32>;
@group(0) @binding(12) var irradiance: texture_cube<f32>;
@group(0) @binding(13) var prefilter: texture_cube<f32>;
@group(0) @binding(14) var brdf: texture_2d<f32>;
@group(0) @binding(15) var linearClamp: sampler;
@group(0) @binding(16) var giLight: texture_2d<f32>;
@group(0) @binding(27) var giGeometry: texture_2d<f32>;
@group(0) @binding(30) var sky: texture_cube<f32>;

// Hammersley GGX integration with the same sample count as EnvironmentSystem.
fn smith(nv:f32,nl:f32,a2:f32)->f32 {
    let gv=nl*sqrt(nv*nv*(1-a2)+a2);
    let gl=nv*sqrt(nl*nl*(1-a2)+a2);
    return .5/max(gv+gl,1e-6);
}
@fragment fn integrate(@builtin(position) pixel:vec4f) -> @location(0) vec4f {
    let nv=pixel.x/256;
    let r=pixel.y/256;
    let a2=r*r*r*r;
    let v=vec3f(sqrt(1-nv*nv),0,nv);
    var sum=vec2f(0);
    for(var i=0u;i<256u;i++){
        let u=f32(i)/256.*6.2831853;
        let y=f32(reverseBits(i))*2.3283064365386963e-10;
        let ct=sqrt((1-y)/max(1+(a2-1)*y,1e-6));
        let st=sqrt(max(0.,1-ct*ct));
        let h=vec3f(sin(u)*st,-cos(u)*st,ct);
        let nl=reflect(-v,h).z;
        let hv=saturate(dot(h,v));
        if(nl>0){
            let fc=pow(1-hv,5);
            sum+=vec2f(1-fc,fc)*(4*smith(nv,nl,a2)*nl*hv/max(ct,1e-4));
        }
    }
    return vec4f(sum/256.,0,1);
}

@vertex fn fullscreen(@builtin(vertex_index) id:u32) -> @builtin(position) vec4f {
    return vec4f(f32(id & 1u)*4-1, f32(id & 2u)*2-1,0,1);
}
fn world(p:vec2i,z:f32) -> vec3f {
    let xy = (vec2f(p)+.5)/f.flags.zw*vec2f(2,-2)+vec2f(-1,1);
    let h = f.inverseVP*vec4f(xy,z,1);
    return h.xyz/h.w;
}
fn distanceZ(p:vec2i) -> f32 {
    return dot(world(p,textureLoad(depth,p,0))-f.eye.xyz,f.forward.xyz);
}
fn sampleShadow(index:u32, position:vec3f, n:vec3f, nl:f32) -> f32 {
    let offset = n*f.texels[index]*f.shadow.w*sqrt(max(0.,1-nl*nl));
    let clip = f.lightVP[index]*vec4f(position+offset,1);
    let uv = clip.xy*vec2f(.5,-.5)+.5;
    if(any(uv<vec2f(0)) || any(uv>vec2f(1)) || clip.z<0 || clip.z>1){ return 1; }
    let origin = vec2f(f32(index%2u),f32(index/2u));
    let padding = .5/f.shadow.y;
    var visibility = 0.;
    for(var y=-1;y<=1;y++){
        for(var x=-1;x<=1;x++){
            let local = clamp(uv+vec2f(f32(x),f32(y))/f.shadow.y,vec2f(padding),vec2f(1-padding));
            let w = f32((2-abs(x))*(2-abs(y)));
            visibility += w*textureSampleCompareLevel(atlas,compare,(origin+local)*.5,clip.z-f.bias[index]);
        }
    }
    return visibility/16.;
}
fn shadow(position:vec3f, n:vec3f, nl:f32) -> vec3f {
    let d = dot(position-f.eye.xyz,f.forward.xyz);
    for(var i=0u;i<u32(f.shadow.x);i++){
        if(d>f.splits[i]){continue;}
        let a = sampleShadow(i,position,n,nl);
        let transition = smoothstep(.9*f.splits[i],f.splits[i],d);
        var b = 1.;
        if(transition>0 && i+1u<u32(f.shadow.x)){ b=sampleShadow(i+1u,position,n,nl); }
        return vec3f(mix(1.,mix(a,b,transition),f.shadow.z),f32(i+1u)*.25,transition);
    }
    return vec3f(1,0,0);
}

struct Lit {
    @location(0) color:vec4f, @location(1) weight:vec4f, @location(2) spec:vec4f
}
fn indirectLight(p:vec2i,pos:vec3f,n:vec3f,fallback:vec3f)->vec3f {
    // Interpolate on the receiver plane. This rejects foreground samples even
    // when the gap in screen coordinates is just one pixel.
    var radianceSum=vec3f(0);
    var weights=0.;
    for(var y=-3;y<=3;y++){
        for(var x=-3;x<=3;x++){
            let tile=p/8+vec2i(x,y);
            if(any(tile<vec2i(0)) || any(tile>=vec2i(textureDimensions(giLight)))){continue;}
            let q=min(tile*8+4,vec2i(f.flags.zw)-1);
            let normal=textureLoad(giGeometry,tile,0).xyz;
            let delta=world(q,textureLoad(depth,q,0))-pos;
            let dist=vec2f(q-p)/8;
            let w=exp(-dot(dist,dist)*.27-abs(dot(n,delta))*30.)*smoothstep(.75,.99,dot(normal,n));
            radianceSum+=textureLoad(giLight,tile,0).rgb*w;
            weights+=w;
        }
    }
    return mix(fallback,radianceSum/max(.001,weights),smoothstep(.05,.4,weights));
}
fn localFalloff(light:LocalLight, pos:vec3f,n:vec3f)->vec3f {
    let delta=light.positionRange.xyz-pos;
    let d2=max(dot(delta,delta),1e-4);
    let ratio=d2/(light.positionRange.w*light.positionRange.w);
    let dir=delta*inverseSqrt(d2);
    let cosOuter=light.colorOuter.a;
    var window=saturate(1-ratio*ratio);
    if(cosOuter>=-1){
        window*=saturate((dot(-dir,light.directionInner.xyz)-cosOuter)/
                         max(light.directionInner.w-cosOuter,1e-4));
    }
    if(window<=0 || dot(n,dir)<=0){return vec3f(0);}
    var visible=1.;
    if(f.lightInfo.y>0 && light.shadow.x>0){
        let distance=sqrt(d2);
        let axis=select(vec3f(0,1,0),vec3f(0,0,1),abs(n.y)>.95);
        let dx=normalize(cross(axis,n))*distance*light.shadow.y;
        let dy=cross(n,dx);
        let radius=select(0,1,light.shadow.y>0);
        var blocked=0.;
        var weight=0.;
        for(var y=-radius;y<=radius;y++){
            for(var x=-radius;x<=radius;x++){
                let offset=dx*f32(x)+dy*f32(y);
                let ray=delta-offset;
                let t=length(ray);
                let w=f32((2-abs(x))*(2-abs(y)));
                if(sceneHit(pos+offset+n*.01,ray/t,.001,t,true).distance<t){blocked+=w;}
                weight+=w;
            }
        }
        visible-=light.shadow.x*blocked/weight;
    }
    return light.colorOuter.rgb*(window*window/d2)*visible;
}
@fragment fn lighting(@builtin(position) pixel:vec4f) -> Lit {
    let p=vec2i(pixel.xy);
    let z=textureLoad(depth,p,0);
    let debug=u32(f.flags.y);
    var result:Lit;
    result.color=f.background;
    if(debug==4u){
        let coord=vec2i(pixel.xy/f.flags.zw*vec2f(textureDimensions(atlas)));
        result.color=vec4f(vec3f(textureLoad(atlas,coord,0)),1);
        return result;
    }
    if(z>=1){
        if(f.light.w>0){
            let dir=normalize(world(p,.5)-f.eye.xyz);
            result.color=vec4f(textureSampleLevel(sky,linearClamp,dir,0).rgb,1);
        }
        return result;
    }
    let nr=textureLoad(normals,p,0);
    let albedo=textureLoad(base,p,0);
    let e=textureLoad(emission,p,0);
    let flags=textureLoad(factors,p,0);
    let pos=world(p,z);
    let n=normalize(nr.xyz);
    let v=normalize(f.eye.xyz-pos);
    let l=f.light.xyz;
    let h=normalize(v+l);
    let nv=max(dot(n,v),.001);
    let nl=saturate(dot(n,l));
    let nh=saturate(dot(n,h));
    let vh=saturate(dot(v,h));
    let r=nr.a;
    let a2=r*r*r*r;
    let d=nh*nh*(a2-1)+1;
    let D=a2/max(3.14159265*d*d,1e-8);
    let G=smith(nv,nl,a2);
    let f0=mix(vec3f(.08*flags.x),albedo.rgb,albedo.a);
    let fresnel=f0+(1-f0)*pow(1-vh,5);
    let diffuse=(1-fresnel)*(1-albedo.a)*albedo.rgb/3.14159265;
    let visibility=shadow(pos,n,nl);
    var direct=(diffuse+fresnel*D*G)*f.sun.rgb*nl*visibility.x;
    if(f.lightInfo.z>0 && nl>0 && sceneHit(pos+n*.005,l,.001,.2,true).distance<.2){direct=vec3f(0);}
    for(var i=0u;i<u32(f.lightInfo.x);i++){
        let source=f.local[i];
        let energy=localFalloff(source,pos,n);
        if(all(energy==vec3f(0))){continue;}
        let toLight=normalize(source.positionRange.xyz-pos);
        let halfVector=normalize(v+toLight);
        let cosine=saturate(dot(n,toLight));
        let ndh=saturate(dot(n,halfVector));
        let fr=f0+(1-f0)*pow(1-saturate(dot(v,halfVector)),5);
        let denominator=ndh*ndh*(a2-1)+1;
        let distribution=a2/max(3.14159265*denominator*denominator,1e-8);
        direct+=energy*cosine*((1-fr)*(1-albedo.a)*albedo.rgb/3.14159265+
                fr*distribution*smith(nv,cosine,a2));
    }
    var indirect=f.ambient.rgb*albedo.rgb*e.a;
    let lut=textureSampleLevel(brdf,linearClamp,vec2f(nv,r),0).xy;
    let compensation=1+f0*(1/max(.001,lut.x+lut.y)-1);
    var weight=vec3f(0);
    var diffuseWeight=albedo.rgb*e.a;
    var incoming=f.ambient.rgb;
    var ibl=vec3f(0);
    if(f.ambient.w>0){
        let diffuseF=f0+(max(vec3f(1-r),f0)-f0)*pow(saturate(1-nv),5);
        weight=(f0*lut.x+lut.y)*compensation*e.a;
        diffuseWeight*=(1-diffuseF)*(1-albedo.a);
        incoming=textureSampleLevel(irradiance,linearClamp,n,0).rgb/3.14159265;
        indirect=diffuseWeight*incoming;
        ibl=weight*textureSampleLevel(prefilter,linearClamp,reflect(-v,n),r*(f.ambient.w-1)).rgb;
    }
    if((u32(f.flags.x)&4u)!=0u){
        let gi=indirectLight(p,pos,n,incoming);
        indirect=gi*diffuseWeight;
        let luma=vec3f(.2126,.7152,.0722);
        let ratio=select(1.,saturate(dot(gi,luma)/max(1e-5,dot(incoming,luma))),dot(incoming,luma)>1e-5);
        let openness=smoothstep(.5,.8,ratio)*(1-smoothstep(.15,.35,r));
        let scale=mix(ratio,1.,openness);
        ibl*=scale;
        weight*=scale;
    }
    result.weight=vec4f(weight,1);
    result.spec=vec4f(ibl,1);
    result.color=vec4f(direct+indirect+ibl+e.rgb,1);
    if(flags.y>.5){
        result.color=vec4f(albedo.rgb+e.rgb,1);
        result.weight=vec4f(0);
        result.spec=vec4f(0);
    }
    if(debug==1u){result.color=vec4f(n*.5+.5,1);}
    if(debug==2u){result.color=vec4f(vec3f(visibility.x),1);}
    if(debug==3u){result.color=vec4f(visibility.yz,0,1);}
    if(debug==5u){result.color=vec4f(vec3f(distanceZ(p)/30.),1);}
    if(debug==8u){result.color=vec4f(agx(indirect),1);}
    if(debug==9u){result.color=vec4f(textureLoad(giLight,p/8,0).aaa/12.,1);}
    if(debug==10u){result.color=vec4f(select(vec3f(.1),vec3f(1,.1,0),dirty(pos)),1);}
    return result;
}
// Linear reference march. A hit must cross the visible surface from in front.
@fragment fn trace(@builtin(position) pixel:vec4f) -> @location(0) vec4f {
    let p=vec2i(pixel.xy);
    let z=textureLoad(depth,p,0);
    let nr=textureLoad(normals,p,0);
    if(z>=1 || nr.a>=.6){return vec4f(0);}
    let pos=world(p,z);
    let n=normalize(nr.xyz);
    let ray=reflect(normalize(pos-f.eye.xyz),n);
    let origin=pos+n*.02;
    var previous=0.;
    var t=.035;
    var front=false;
    for(var i=0;i<48;i++){
        let point=origin+ray*t;
        let h=f.vp*vec4f(point,1);
        let uv=h.xy/h.w*vec2f(.5,-.5)+.5;
        if(h.w<=0 || any(uv<=vec2f(0)) || any(uv>=vec2f(1)) || t>30){break;}
        let q=vec2i(uv*f.flags.zw);
        let dz=dot(point-f.eye.xyz,f.forward.xyz)-distanceZ(q);
        if(front && dz>=0){
            var lo=previous;
            var hi=t;
            var hit=q;
            for(var j=0;j<5;j++){
                let mid=(lo+hi)*.5;
                let samplePos=origin+ray*mid;
                let m=f.vp*vec4f(samplePos,1);
                let coord=vec2i((m.xy/m.w*vec2f(.5,-.5)+.5)*f.flags.zw);
                if(dot(samplePos-f.eye.xyz,f.forward.xyz)>distanceZ(coord)){
                    hit=coord;
                    hi=mid;
                }else{lo=mid;}
            }
            let residual=dot(origin+ray*hi-f.eye.xyz,f.forward.xyz)-distanceZ(hit);
            if(residual>.3+.02*hi){return vec4f(0);}
            let hn=textureLoad(normals,hit,0).xyz;
            let hitUV=(vec2f(hit)+.5)/f.flags.zw;
            let edge=min(hitUV,1-hitUV);
            let confidence=smoothstep(0.,.09,min(edge.x,edge.y))*(1-smoothstep(.35,.6,nr.a))
                *smoothstep(0.,.2,-dot(hn,ray))*(1-smoothstep(23.,30.,hi));
            let c=textureLoad(hdr,hit,0).rgb;
            return vec4f(c/(1+max(max(c.r,c.g),c.b)),1)*confidence;
        }
        front=dz<0;
        previous=t;
        t=t*1.11+.024;
    }
    return vec4f(0);
}
fn filterHits(p:vec2i,axis:vec2i)->vec4f {
    let n=textureLoad(normals,p,0);
    if(n.a>=.6 || n.a==0){return vec4f(0);}
    let z=distanceZ(p);
    var sum=vec4f(0);
    var weights=0.;
    let sigma=max(.65,n.a*6);
    for(var i=-4;i<=4;i++){
        let q=clamp(p+axis*i,vec2i(0),vec2i(f.flags.zw)-1);
        let m=textureLoad(normals,q,0);
        let w=exp(-.5*f32(i*i)/(sigma*sigma)-abs(distanceZ(q)-z)*16.-abs(n.a-m.a)*25.)
            *smoothstep(.88,.99,dot(n.xyz,m.xyz));
        sum+=textureLoad(reflection,q,0)*w;
        weights+=w;
    }
    return sum/max(weights,.0001);
}
@fragment fn blur(@builtin(position) pixel:vec4f) -> @location(0) vec4f {
    return filterHits(vec2i(pixel.xy),vec2i(1,0));
}

// Base AgX look from passthrough.ps.hlsl. The canvas uses an unorm view.
fn agx(c:vec3f)->vec3f {
    let inset=mat3x3f(vec3f(.84247906,.0784336,.07922375),vec3f(.04232824,.87846864,.07916613),
                       vec3f(.04237565,.0784336,.87914297));
    let outset=mat3x3f(vec3f(1.196879,-.09802088,-.09902974),vec3f(-.05289685,1.15190313,-.09896118),
                        vec3f(-.05297164,-.09804345,1.15107367));
    let x=saturate((log2(max(c*inset,vec3f(1e-10)))+12.47393)/16.5);
    let x2=x*x;
    let x4=x2*x2;
    let y=15.5*x4*x2-40.14*x4*x+31.96*x4-6.868*x2*x+.4298*x2+.1191*x-.00232;
    let linear=pow(saturate(y*outset),vec3f(2.2));
    return select(linear*12.92,1.055*pow(linear,vec3f(1/2.4))-.055,linear>vec3f(.0031308));
}
@fragment fn composite(@builtin(position) pixel:vec4f) -> @location(0) vec4f {
    let p=vec2i(pixel.xy);
    var color=textureLoad(hdr,p,0).rgb;
    var reflectionHit=vec4f(0);
    if((u32(f.flags.x)&2u)!=0u){reflectionHit=filterHits(p,vec2i(0,1));}
    let hit=reflectionHit.rgb/max(.0001,reflectionHit.a);
    let radiance=hit/max(.0001,1-max(max(hit.r,hit.g),hit.b));
    if(f.flags.y==6){return vec4f(vec3f(reflectionHit.a),1);}
    if(f.flags.y==7){return vec4f(agx(radiance),1);}
    if(f.flags.y!=0){return vec4f(color,1);}
    color+=reflectionHit.a*(radiance*textureLoad(specWeight,p,0).rgb-textureLoad(specLight,p,0).rgb);
    return vec4f(agx(color*f.eye.w),1);
}

// Screen probes. The shared collision::SceneBvh arrays stay in their CPU layout.
// Ray directions in object space remain unnormalized so hit t stays in world units.
struct Node { lo:vec3f, first:u32, hi:vec3f, count:u32 }
struct Triangle { a:vec3f, primitive:u32, b:vec3f, pad0:u32, c:vec3f, pad1:u32 }
struct Instance {
    ix:vec4f, iy:vec4f, iz:vec4f, x:vec4f, y:vec4f, z:vec4f,
    nodes:u32, triangles:u32, material:u32, flags:u32, alpha0:vec4u, alpha1:vec4u
}
struct Paint { diffuse:vec4f, emission:vec4f, span:vec4u }
struct Hit { distance:f32, normal:vec3f, material:u32, surface:u32 }
@group(0) @binding(17) var<storage,read> sceneNodes:array<Node>;
@group(0) @binding(18) var<storage,read> instances:array<Instance>;
@group(0) @binding(19) var<storage,read> meshNodes:array<Node>;
@group(0) @binding(20) var<storage,read> triangles:array<Triangle>;
@group(0) @binding(21) var<storage,read> paint:array<Paint>;
@group(0) @binding(22) var probeOut:texture_storage_2d<rgba16float,write>;
@group(0) @binding(23) var geometryOut:texture_storage_2d<rgba16float,write>;
@group(0) @binding(24) var previousLight:texture_2d<f32>;
@group(0) @binding(25) var previousGeo:texture_2d<f32>;
@group(0) @binding(26) var farField:texture_2d<f32>;
struct PatchLight { direct:vec4f, reflected:vec4f }
@group(0) @binding(28) var<storage,read_write> cache:array<PatchLight>;
@group(0) @binding(30) var<storage,read> priorCache:array<PatchLight>;
@group(0) @binding(29) var<storage,read_write> tests:array<vec4f>;

// One cache entry per instanced triangle. Cache the illuminated patch before
// visibility. Evaluate shadow visibility at the actual hit, not the centroid,
// so large wall triangles retain all of the projected shadow detail.
@compute @workgroup_size(64)
fn updateSurfaces(@builtin(workgroup_id) group:vec3u,@builtin(local_invocation_index) lane:u32) {
    let inst=instances[group.x];
    let material=paint[inst.material];
    if(material.span.z==0u){return;}
    let normalTransform=mat3x3f(inst.ix.xyz,inst.iy.xyz,inst.iz.xyz);
    for(var i=lane;i<material.span.y;i+=64u){
        let tri=triangles[inst.triangles+i];
        let n=normalize(normalTransform*cross(tri.b-tri.a,tri.c-tri.a));
        let nl=saturate(dot(n,f.light.xyz));
        // A wall facing away from the sun can still receive and scatter light
        // from the floor. Trace against the scene, never the cache being written.
        // Bound the extra work per instance on finely tessellated meshes.
        let taps=min(64u,4096u/material.span.y);
        var bounce=vec3f(0);
        for(var j=0u;j<taps;j++){
            let u=sqrt((f32(j)+.5)/f32(taps));
            let v=fract(f32(j)*.754877666+.5);
            let point=vec4f(mix(tri.a,mix(tri.b,tri.c,v),u),1);
            let pos=vec3f(dot(inst.x,point),dot(inst.y,point),dot(inst.z,point));
            let o=pos+n*.012;
            // Integrate near-field emitters over the triangle footprint. A
            // single probe landing next to a point light is a poor estimator
            // of the mean radiance of an entire wall.
            for(var k=0u;k<u32(f.lightInfo.x);k++){
                let light=f.local[k];
                let l=normalize(light.positionRange.xyz-pos);
                bounce+=localFalloff(light,pos,n)*saturate(dot(n,l))/3.14159265;
            }
            let dir=sampleDirection(j,taps,n);
            let hit=sceneHit(o,dir,.001,50,false);
            if(hit.distance>=50){
                if(f.ambient.w>0){bounce+=textureSampleLevel(prefilter,linearClamp,dir,0).rgb;}
                else{bounce+=f.ambient.rgb;}
            }else if(dot(dir,hit.normal)<0){
                let source=paint[hit.material];
                let cosine=saturate(dot(hit.normal,f.light.xyz));
                let at=o+dir*hit.distance+hit.normal*.012;
                let lit=cosine>0 && sceneHit(at,f.light.xyz,.001,100,true).distance>=100;
                let secondary=priorCache[source.span.x+hit.surface].reflected.rgb;
                bounce+=source.emission.rgb+secondary+
                        select(vec3f(0),source.diffuse.rgb*f.sun.rgb*cosine/3.14159265,lit);
            }
        }
        cache[material.span.x+i]=PatchLight(vec4f(material.diffuse.rgb*f.sun.rgb*nl/3.14159265,1),
            vec4f(material.diffuse.rgb*bounce/f32(max(1u,taps)),1));
    }
}

fn overlaps(node:Node,origin:vec3f,inv:vec3f,tMin:f32,tMax:f32)->bool {
    let a=(node.lo-origin)*inv;
    let b=(node.hi-origin)*inv;
    let lo=min(a,b);
    let hi=max(a,b);
    return max(max(lo.x,lo.y),max(lo.z,tMin))<=min(min(hi.x,hi.y),min(hi.z,tMax));
}
fn inverseRay(d:vec3f)->vec3f {
    return 1/select(d,vec3f(1e-12),abs(d)<vec3f(1e-12));
}
fn traceMesh(inst:Instance,o:vec3f,d:vec3f,near:f32,far:f32)->Hit {
    let a=vec4f(o,1);
    let origin=vec3f(dot(inst.ix,a),dot(inst.iy,a),dot(inst.iz,a));
    let inverse=mat3x3f(inst.ix.xyz,inst.iy.xyz,inst.iz.xyz);
    let ray=d*inverse;
    let inv=inverseRay(ray);
    var stack:array<u32,32>;
    var count=1u;
    var hit=Hit(far,vec3f(0),inst.material,0);
    loop {
        if(count==0u){break;}
        count--;
        let node=meshNodes[inst.nodes+stack[count]];
        if(!overlaps(node,origin,inv,near,hit.distance)){continue;}
        if(node.count==0u){
            if(count+2u<=32u){
                stack[count]=node.first+1u;
                stack[count+1u]=node.first;
                count+=2u;
            }
            continue;
        }
        for(var i=0u;i<node.count;i++){
            let tri=triangles[inst.triangles+node.first+i];
            let e1=tri.b-tri.a;
            let e2=tri.c-tri.a;
            let p=cross(ray,e2);
            let det=dot(e1,p);
            if(abs(det)<1e-9){continue;}
            let delta=origin-tri.a;
            let u=dot(delta,p)/det;
            let q=cross(delta,e1);
            let v=dot(ray,q)/det;
            let t=dot(e2,q)/det;
            if(u>=0 && v>=0 && u+v<=1 && t>=near && t<hit.distance){
                hit.distance=t;
                hit.normal=normalize(inverse*cross(e1,e2));
                hit.surface=node.first+i;
            }
        }
    }
    return hit;
}
fn sceneHit(o:vec3f,d:vec3f,near:f32,far:f32,occlusion:bool)->Hit {
    var hit=Hit(far,vec3f(0),0u,0u);
    let inv=inverseRay(d);
    var stack:array<u32,32>;
    var count=1u;
    loop {
        if(count==0u){break;}
        count--;
        let node=sceneNodes[stack[count]];
        if(!overlaps(node,o,inv,near,hit.distance)){continue;}
        if(node.count==0u){
            if(count+2u<=32u){
                stack[count]=node.first+1u;
                stack[count+1u]=node.first;
                count+=2u;
            }
            continue;
        }
        for(var i=0u;i<node.count;i++){
            let inst=instances[node.first+i];
            if(occlusion && (inst.flags&2u)!=0u){continue;}
            let result=traceMesh(inst,o,d,near,hit.distance);
            if(occlusion && result.distance<far){return result;}
            if(result.distance<hit.distance){hit=result;}
        }
    }
    return hit;
}

// One-shot CPU/GPU contract test. Input pairs are overwritten by the hit.
@compute @workgroup_size(8)
fn checkRays(@builtin(local_invocation_index) lane:u32) {
    let o=tests[lane*2u].xyz;
    let dir=tests[lane*2u+1u].xyz;
    let h=sceneHit(o,dir,.001,100.,false);
    tests[lane*2u]=vec4f(h.normal,h.distance);
    tests[lane*2u+1u]=vec4f(f32(h.material),0,0,0);
}

// Lambertian outgoing radiance. A back-facing first hit still blocks a ray.
fn radiance(o:vec3f,d:vec3f,near:f32,far:f32)->vec4f {
    let h=sceneHit(o,d,near,far,false);
    if(h.distance>=far){
        if(far<10){return vec4f(0,0,0,1);}
        var sky=f.ambient.rgb;
        if(f.ambient.w>0){sky=textureSampleLevel(prefilter,linearClamp,d,0).rgb;}
        return vec4f(sky,0);
    }
    if(dot(d,h.normal)>0){return vec4f(0);}
    let material=paint[h.material];
    let nl=saturate(dot(h.normal,f.light.xyz));
    let visibility=shadow(o+d*h.distance,h.normal,nl).x;
    let surface=cache[material.span.x+h.surface];
    var outgoing=surface.direct.rgb*visibility+surface.reflected.rgb+material.emission.rgb;
    return vec4f(outgoing,0);
}
fn sampleDirection(index:u32,count:u32,n:vec3f)->vec3f {
    let angle=f32(index)*2.39996323;
    let radius=sqrt((f32(index)+.5)/f32(count));
    let axis=select(vec3f(0,1,0),vec3f(0,0,1),abs(n.y)>.95);
    let t=normalize(cross(axis,n));
    return (cos(angle)*t+sin(angle)*cross(n,t))*radius+n*sqrt(1-radius*radius);
}

// One far probe per 16x16 tile. Match the near ray direction to its far interval.
// Store the directional distribution rather than its average.
@compute @workgroup_size(64)
fn farCascade(@builtin(workgroup_id) tile:vec3u,@builtin(local_invocation_index) lane:u32) {
    let p=min(vec2i(tile.xy)*16+8,vec2i(f.flags.zw)-1);
    let z=textureLoad(depth,p,0);
    let outPos=vec2i(tile.xy)*8+vec2i(i32(lane%8u),i32(lane/8u));
    if(z>=1){textureStore(probeOut,outPos,vec4f(0));return;}
    let n=normalize(textureLoad(normals,p,0).xyz);
    let o=world(p,z)+n*.015;
    let dir=sampleDirection(lane,64u,n);
    textureStore(probeOut,outPos,radiance(o,dir,1.5,50));
}

fn dirty(pos:vec3f)->bool {
    return all(pos>=f.dirtyLo.xyz-.35) && all(pos<=f.dirtyHi.xyz+.35);
}
var<workgroup> samples:array<vec3f,64>;
@compute @workgroup_size(64)
fn gather(@builtin(workgroup_id) tile:vec3u,@builtin(local_invocation_index) lane:u32) {
    let p=min(vec2i(tile.xy)*8+4,vec2i(f.flags.zw)-1);
    let z=textureLoad(depth,p,0);
    let pos=world(p,z);
    let n=textureLoad(normals,p,0).xyz;
    let o=pos+n*.015;
    var value=vec3f(0);
    if(z<1){
        let dir=sampleDirection(lane,64u,n);
        let fp=min(vec2i(tile.xy/2u)*16+8,vec2i(f.flags.zw)-1);
        let fnormal=textureLoad(normals,fp,0).xyz;
        let delta=world(fp,textureLoad(depth,fp,0))-pos;
        if(f.gi.y>0 && dot(fnormal,n)>.99 && abs(dot(n,delta))<.08){
            // The adjacent far probe can start behind a thin wall that is
            // just beyond our near interval. Cover the offset between origins
            // before accepting its radiance. Opaque hits have zero transmission.
            let overlap=min(1.,2.*length(delta));
            let close=radiance(o,dir,.002,1.5+overlap);
            let coord=vec2i(tile.xy/2u)*8+vec2i(i32(lane%8u),i32(lane/8u));
            value=close.rgb+close.a*textureLoad(farField,coord,0).rgb;
        }else{
            value=radiance(o,dir,.002,50).rgb;
        }
    }
    samples[lane]=value;
    workgroupBarrier();
    for(var stride=32u;stride>0u;stride/=2u){
        if(lane<stride){samples[lane]+=samples[lane+stride];}
        workgroupBarrier();
    }
    if(lane==0u){
        let coord=vec2i(tile.xy);
        var light=samples[0]/64.;
        var age=1.;
        let previous=f.previousVP*vec4f(pos,1);
        let uv=previous.xy/previous.w*vec2f(.5,-.5)+.5;
        if(f.gi.x>0 && !dirty(pos) && previous.w>0 && all(uv>=vec2f(0)) && all(uv<vec2f(1))){
            let q=vec2i(uv*f.flags.zw/8);
            let last=textureLoad(previousGeo,q,0);
            let delta=abs(last.a-dot(pos-f.previousEye.xyz,f.previousForward.xyz));
            if(dot(last.xyz,n)>.99 && delta<.03+.01*last.a){
                let history=textureLoad(previousLight,q,0);
                age=min(12.,history.a+1);
                // Clamp unexpected outgoing light changes, e.g. a distant shadow.
                let radius=.02+light*.2;
                light=mix(clamp(history.rgb,light-radius,light+radius),light,1/age);
            }
        }
        textureStore(probeOut,coord,vec4f(light,age));
        textureStore(geometryOut,coord,vec4f(n,distanceZ(p)));
    }
}
