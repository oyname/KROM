// Screen-space passes for the opt-in quality profile.

struct Frame {
    vp: mat4x4f, inverseVP: mat4x4f, lightVP: array<mat4x4f,4>,
    eye: vec4f, forward: vec4f, light: vec4f, sun: vec4f, ambient: vec4f,
    splits: vec4f, texels: vec4f, bias: vec4f, shadow: vec4f, flags: vec4f,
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
@fragment fn lighting(@builtin(position) pixel:vec4f) -> Lit {
    let p=vec2i(pixel.xy);
    let z=textureLoad(depth,p,0);
    let debug=u32(f.flags.y);
    var result:Lit;
    result.color=vec4f(.05,.07,.1,1);
    if(debug==4u){
        let coord=vec2i(pixel.xy/f.flags.zw*vec2f(textureDimensions(atlas)));
        result.color=vec4f(vec3f(textureLoad(atlas,coord,0)),1);
        return result;
    }
    if(z>=1){return result;}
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
    let k=(r+1)*(r+1)/8;
    let G=.25/((nv*(1-k)+k)*(nl*(1-k)+k));
    let f0=mix(vec3f(.08*flags.x),albedo.rgb,albedo.a);
    let fresnel=f0+(1-f0)*pow(1-vh,5);
    let diffuse=(1-fresnel)*(1-albedo.a)*albedo.rgb/3.14159265;
    let visibility=shadow(pos,n,nl);
    let direct=(diffuse+fresnel*D*G)*f.sun.rgb*nl*visibility.x;
    let indirect=f.ambient.rgb*albedo.rgb*e.a;
    let weight=(f0+(max(vec3f(1-r),f0)-f0)*pow(saturate(1-nv),5))*e.a;
    let ibl=vec3f(0);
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
    return vec4f(agx(color),1);
}
