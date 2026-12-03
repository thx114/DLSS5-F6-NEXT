#include "dlssnr_detail_reuse.hlsl"

groupshared float4 samples[64];
groupshared float2 targets[64];
groupshared float weights[64];
groupshared float normal[11][23];
groupshared float pivotRow[23];
groupshared float gramNorm[11];
groupshared float4 model[3];
groupshared float cameraNorm;
groupshared float depthColumnScale;

float4 CameraSample(uint2 tile, float2 offset, out float2 target)
{
    uint2 size=uint2(motionWidth,motionHeight);
    uint2 texel=min(size-1u,uint2((tile+offset)*size/8.0));
    float2 factor=float2(1.0,float(scenePictureHeight)/scenePictureWidth);
    float2 position=((texel+0.5)/size-0.5)*factor;
    float2 flow=t4.Load(int3(uint2(motionBaseX,motionBaseY)+texel,0)).xy*float2(mvScaleX,mvScaleY)/size;
    float raw=t5.Load(int3(uint2(depthBaseX,depthBaseY)+texel,0)).r;
    float depth=depthInverted!=0u ? raw : 1.0-raw;
    target=position+flow*factor;
    if (!(depth>1e-5 && depth<=1 && all(abs(flow)<=1))) {target=0;return 0;}
    return float4(position,1,depth*12.5);
}

float2 Column(uint index,float4 sample,float2 target)
{
    if(index<4) return float2(sample[index],0);
    if(index<8) return float2(0,sample[index-4]);
    return -target*(index==8 ? sample.x : index==9 ? sample.y : sample.w);
}

float2 FitResidual(float4 sample,float2 target)
{
    float divisor=dot(model[2],sample);
    if (!(divisor>0.1)) return 10000.0;
    return (float2(dot(model[0],sample),dot(model[1],sample))/divisor-target)*scenePictureWidth;
}

[numthreads(8,8,1)]
void CameraFitMain(uint3 local : SV_GroupThreadID,uint lane : SV_GroupIndex)
{
    float2 target;
    float4 sample=CameraSample(local.xy,float2(.25,6.5/12.0),target);
    samples[lane]=sample; targets[lane]=target; weights[lane]=sample.z;
    if(lane==0) cameraNorm=0;
    GroupMemoryBarrierWithGroupSync();
    if(lane==0)
    {
        float squared=0, count=0;
        for(uint tap=0;tap<64;++tap){squared+=samples[tap].w*samples[tap].w;count+=samples[tap].z;}
        depthColumnScale=clamp(.5*sqrt(count/max(squared,1e-10)),1.0,64.0);
    }
    GroupMemoryBarrierWithGroupSync();
    sample.w*=depthColumnScale;
    samples[lane]=sample;
    GroupMemoryBarrierWithGroupSync();
    [loop] for(uint iteration=0;iteration<3;++iteration)
    {
        for(uint entry=lane;entry<132;entry+=64)
        {
            uint row=entry/12, col=entry%12;
            float sum=0;
            [loop] for(uint tap=0;tap<64;++tap)
            {
                float4 observation=samples[tap];float2 aim=targets[tap];
                sum+=weights[tap]*dot(Column(row,observation,aim),col==11 ? aim : Column(col,observation,aim));
            }
            normal[row][col]=sum;
            if(col<11) normal[row][12+col]=row==col ? 1.0 : 0.0;
        }
        GroupMemoryBarrierWithGroupSync();
        if(lane<11){float sum=0;for(uint col=0;col<11;++col) sum+=abs(normal[lane][col]);gramNorm[lane]=sum;}
        GroupMemoryBarrierWithGroupSync();
        [loop] for(uint pivot=0;pivot<11;++pivot)
        {
            if(lane<23) pivotRow[lane]=normal[pivot][lane]/max(normal[pivot][pivot],1e-10);
            GroupMemoryBarrierWithGroupSync();
            if(lane<11)
            {
                float factor=normal[lane][pivot];
                [loop] for(uint col=0;col<23;++col) normal[lane][col]=lane==pivot ? pivotRow[col] : normal[lane][col]-factor*pivotRow[col];
            }
            GroupMemoryBarrierWithGroupSync();
        }
        if(lane==0)
        {
            model[0]=float4(normal[0][11],normal[1][11],normal[2][11],normal[3][11]);
            model[1]=float4(normal[4][11],normal[5][11],normal[6][11],normal[7][11]);
            model[2]=float4(normal[8][11],normal[9][11],1,normal[10][11]);
        }
        GroupMemoryBarrierWithGroupSync();
        weights[lane]=sample.z/max(1.0,length(FitResidual(sample,target)));
        GroupMemoryBarrierWithGroupSync();
    }
    if(lane==0)
    {
        model[0].w*=depthColumnScale;model[1].w*=depthColumnScale;model[2].w*=depthColumnScale;
        float norm=0,inverseNorm=0;
        for(uint row=0;row<11;++row){float sum=0;for(uint col=0;col<11;++col) sum+=abs(normal[row][12+col]);inverseNorm=max(inverseNorm,sum);norm=max(norm,gramNorm[row]);}
        float3 first=float3(model[0].x,model[1].x,model[2].x),second=float3(model[0].y,model[1].y,model[2].y),third=float3(model[0].z,model[1].z,1);
        float4 coeff=float4(first.z*second.z,first.z,second.z,first.z*first.z-second.z*second.z);
        float4 rhs=float4(-dot(first.xy,second.xy),-dot(first.xy,third.xy),-dot(second.xy,third.xy),dot(second.xy,second.xy)-dot(first.xy,first.xy));
        float focal2=dot(coeff,rhs)/max(1e-10,dot(coeff,coeff));
        const bool smallTurn=dot(coeff,coeff)<=.03*.03;
        if(norm*inverseNorm<40000 && (!smallTurn || abs(model[2].w)>.01) && focal2>.16 && focal2<1.44)
        {
            float focal=sqrt(focal2);first.z*=focal;second.z*=focal;third.xy/=focal;
            float3 norms=float3(dot(first,first),dot(second,second),dot(third,third));
            float avg=dot(norms,1.0/3.0);
            const float determinant=dot(cross(first,second),third);
            const float tolerance=(smallTurn ? .0025 : .01)*avg;
            if(determinant>0 && all(abs(norms-avg)<tolerance) &&
               all(abs(float3(dot(first,second),dot(second,third),dot(first,third)))<tolerance))
                cameraNorm=smallTurn ? pow(determinant,1.0/3.0) : sqrt(avg);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    float2 heldTarget;float4 held=CameraSample(local.xy,float2(.75,7.5/12.0),heldTarget);
    float error=length(FitResidual(held,heldTarget));
    samples[lane]=float4(sample.z,held.z,held.z*(error<=min(3.0,scenePictureWidth*.001172)),held.z*(error<=min(1.5,scenePictureWidth*.000586)));
    GroupMemoryBarrierWithGroupSync();
    if(lane==0)
    {
        float4 counts=0;bool coverage=true;
        for(uint quadrant=0;quadrant<4;++quadrant){float4 subtotal=0;for(uint index=0;index<16;++index)subtotal+=samples[(quadrant/2*4+index/4)*8+quadrant%2*4+index%4];coverage=coverage && all(subtotal.xy>=8);counts+=subtotal;}
        bool valid=coverage && all(counts.xy>=48) && counts.z>=.9*counts.y && counts.w>=.5*counts.y && cameraNorm>0;
        u0[uint2(0,0)]=model[0];u0[uint2(1,0)]=model[1];u0[uint2(2,0)]=model[2];u0[uint2(3,0)]=valid ? cameraNorm : 0;
    }
}
