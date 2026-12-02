#version 450
layout(binding=0) uniform sampler2D original_image;
layout(push_constant) uniform Mode {vec4 options;} p;
layout(location=0) in vec2 uv;
layout(location=0) out vec4 output_color;
vec3 srgb_encode(vec3 c){return mix(c*12.92,1.055*pow(max(c,0),vec3(1/2.4))-.055,greaterThan(c,vec3(.0031308)));}
vec3 pq_decode(vec3 c){vec3 a=pow(max(c,0),vec3(1/78.84375));return pow(max(a-.8359375,0)/max(18.8515625-18.6875*a,vec3(.000001)),vec3(1/.1593017578125))*10000;}
void main(){vec3 c=texture(original_image,uv).rgb;
    if(p.options.x==2){c=pq_decode(c)/200;c=vec3(dot(vec3(1.660491,-.587641,-.072850),c),dot(vec3(-.124550,1.132900,-.008349),c),dot(vec3(-.018151,-.100579,1.118730),c));c=srgb_encode(clamp(c,0,1));}
    else if(p.options.x==1)c=srgb_encode(clamp(c/2.5,0,1));output_color=vec4(c,1);
}
