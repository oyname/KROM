// Opt-in pass profiling for Chrome. Only enabled in the separate diagnostic run.
// Collect a bounded number of samples without serializing normal scene submission.
module.exports=function install() {
    const metrics=window.gpuTimings={supported:false,samples:[]};
    const request=GPUAdapter.prototype.requestDevice;
    GPUAdapter.prototype.requestDevice=async function(descriptor={}) {
        if(!this.features.has("timestamp-query")) return request.call(this,descriptor);
        const device=await request.call(this,{...descriptor,
            requiredFeatures:[...new Set([...(descriptor.requiredFeatures||[]),"timestamp-query"])]});
        metrics.supported=true;
        const queue=device.queue;
        const encoderFactory=device.createCommandEncoder.bind(device);
        const submit=queue.submit.bind(queue);
        const pending=new WeakMap();
        const querySet=device.createQuerySet({type:"timestamp",count:40});
        const resolve=device.createBuffer({size:320,usage:GPUBufferUsage.QUERY_RESOLVE|GPUBufferUsage.COPY_SRC});
        const output=device.createBuffer({size:320,usage:GPUBufferUsage.COPY_DST|GPUBufferUsage.MAP_READ});
        let busy=false;
        device.createCommandEncoder=(...args)=>{
            const encoder=encoderFactory(...args);
            if(busy || metrics.samples.length>=100 || !window.Module?.galleryPresented) return encoder;
            const labels=[];
            for(const method of ["beginRenderPass","beginComputePass"]) {
                const begin=encoder[method].bind(encoder);
                encoder[method]=(descriptor={})=>{
                    if(labels.length>=20 || descriptor.timestampWrites) return begin(descriptor);
                    const start=2*labels.length;
                    labels.push(descriptor.label || method);
                    return begin({...descriptor,timestampWrites:{querySet,
                        beginningOfPassWriteIndex:start,endOfPassWriteIndex:start+1}});
                };
            }
            const finish=encoder.finish.bind(encoder);
            encoder.finish=(...args)=>{
                if(labels.length<3 || busy) return finish(...args);
                encoder.resolveQuerySet(querySet,0,labels.length*2,resolve,0);
                encoder.copyBufferToBuffer(resolve,0,output,0,16*labels.length);
                const cmd=finish(...args);
                pending.set(cmd,labels);
                busy=true;
                return cmd;
            };
            return encoder;
        };
        queue.submit=commands=>{
            submit(commands);
            for(const cmd of commands) {
                const labels=pending.get(cmd);
                if(!labels) continue;
                const frame=Module.galleryPresented;
                output.mapAsync(GPUMapMode.READ).then(()=>{
                    const data=new BigUint64Array(output.getMappedRange());
                    const times=labels.map((_,i)=>Number(data[i*2+1]-data[i*2])/1e6);
                    metrics.samples.push({frame,labels,times});
                    output.unmap();
                    busy=false;
                });
            }
        };
        return device;
    };
};
