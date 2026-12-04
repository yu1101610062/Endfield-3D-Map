#pragma once
namespace endfield_map::presentation::shaders {
inline constexpr char map[]=R"(
cbuffer Transform:register(b0){float4 row0,row1,row2,options;};
struct Input{float3 position:POSITION;float4 color:COLOR;};
struct Output{float4 position:SV_POSITION;float4 color:COLOR;float section:TEXCOORD;};
Output vs_main(Input i){
    Output o;float4 p=float4(i.position,1);
    o.position=float4(dot(row0,p),dot(row1,p),dot(row2,p),1);
    o.color=float4(i.color.rgb,i.color.a*options.x);
    if(options.y==0 && options.w>0){
        float other=smoothstep(options.w*.5,options.w*2,abs(i.position.y-options.z));
        float grey=dot(i.color.rgb,float3(.2126,.7152,.0722));
        o.color.rgb=lerp(i.color.rgb,grey.xxx,.12+.53*other)*(.88-.34*other);
    }
    o.section=options.y==2?(i.position.z-options.z)/options.w:options.y==3?(i.position.y-options.z)/options.w:0;
    return o;
}
float4 ps_main(Output i):SV_TARGET{if(abs(i.section)>1)discard;return float4(i.color.rgb*i.color.a,i.color.a);}
)";
inline constexpr char composite[]=R"(
cbuffer Mode:register(b0){float4 options;};
Texture2D game_image:register(t0);Texture2D overlay_image:register(t1);SamplerState linear_sampler:register(s0);
struct Output{float4 position:SV_POSITION;float2 uv:TEXCOORD;};
Output vs_main(uint id:SV_VertexID){Output o;o.uv=float2((id<<1)&2,id&2);o.position=float4(o.uv.x*2-1,1-o.uv.y*2,0,1);return o;}
float3 srgb_decode(float3 c){return float3(c.r<=.04045?c.r/12.92:pow(max((c.r+.055)/1.055,0),2.4),c.g<=.04045?c.g/12.92:pow(max((c.g+.055)/1.055,0),2.4),c.b<=.04045?c.b/12.92:pow(max((c.b+.055)/1.055,0),2.4));}
float3 srgb_encode(float3 c){return float3(c.r<=.0031308?c.r*12.92:1.055*pow(max(c.r,0),1/2.4)-.055,c.g<=.0031308?c.g*12.92:1.055*pow(max(c.g,0),1/2.4)-.055,c.b<=.0031308?c.b*12.92:1.055*pow(max(c.b,0),1/2.4)-.055);}
float3 pq_decode(float3 c){float3 a=pow(max(c,0),1/78.84375);return pow(max(a-.8359375,0)/max(18.8515625-18.6875*a,.000001),1/.1593017578125)*10000;}
float3 pq_encode(float3 c){float3 a=pow(max(c/10000,0),.1593017578125);return pow((.8359375+18.8515625*a)/(1+18.6875*a),78.84375);}
float4 ps_main(Output i):SV_TARGET{float4 g=game_image.Sample(linear_sampler,i.uv),u=overlay_image.Sample(linear_sampler,i.uv);float3 c=srgb_decode(u.a>0?u.rgb/u.a:0);
 if(options.x==2){c=float3(dot(float3(.627404,.329283,.043313),c),dot(float3(.069097,.919540,.011362),c),dot(float3(.016391,.088013,.895595),c))*options.y;return float4(pq_encode(lerp(pq_decode(g.rgb),c,u.a)),g.a);}
 if(options.x==1)return float4(lerp(g.rgb,c*options.y/80,u.a),g.a);
 c=lerp(srgb_decode(g.rgb),c,u.a);return float4(options.z!=0?c:srgb_encode(c),g.a);}
float4 ps_roi(Output i):SV_TARGET{float3 c=game_image.Sample(linear_sampler,i.uv).rgb;
 if(options.x==2){c=pq_decode(c)/200;c=float3(dot(float3(1.660491,-.587641,-.072850),c),dot(float3(-.124550,1.132900,-.008349),c),dot(float3(-.018151,-.100579,1.118730),c));c=srgb_encode(saturate(c));}
 else if(options.x==1)c=srgb_encode(saturate(c/2.5));return float4(c,1);}
)";
}
