#version 450
layout(binding=0) uniform sampler2D original_image;
layout(binding=1) uniform sampler2D overlay_image;
layout(push_constant) uniform Mode {vec4 options;} p; // encoding, paper white nits, sRGB target, reserved
layout(location=0) in vec2 uv;
layout(location=0) out vec4 output_color;
vec3 srgb_decode(vec3 c){return mix(c/12.92,pow(max((c+.055)/1.055,0),vec3(2.4)),greaterThan(c,vec3(.04045)));}
vec3 srgb_encode(vec3 c){return mix(c*12.92,1.055*pow(max(c,0),vec3(1/2.4))-.055,greaterThan(c,vec3(.0031308)));}
vec3 pq_decode(vec3 c){vec3 a=pow(max(c,0),vec3(1/78.84375));return pow(max(a-.8359375,0)/max(18.8515625-18.6875*a,vec3(.000001)),vec3(1/.1593017578125))*10000;}
vec3 pq_encode(vec3 c){vec3 a=pow(max(c/10000,0),vec3(.1593017578125));return pow((.8359375+18.8515625*a)/(1+18.6875*a),vec3(78.84375));}
void main(){
    vec4 game=texture(original_image,uv),ui=texture(overlay_image,uv);
    vec3 c=srgb_decode(ui.a>0?ui.rgb/ui.a:vec3(0));
    if(p.options.x==2){ // HDR10: blend in linear BT.2020 luminance.
        c=vec3(dot(vec3(.627404,.329283,.043313),c),dot(vec3(.069097,.919540,.011362),c),dot(vec3(.016391,.088013,.895595),c))*p.options.y;
        output_color=vec4(pq_encode(mix(pq_decode(game.rgb),c,ui.a)),game.a);
    }else if(p.options.x==1)output_color=vec4(mix(game.rgb,c*p.options.y/80,ui.a),game.a); // scRGB
    else {c=mix(srgb_decode(game.rgb),c,ui.a);output_color=vec4(p.options.z!=0?c:srgb_encode(c),game.a);}
}
