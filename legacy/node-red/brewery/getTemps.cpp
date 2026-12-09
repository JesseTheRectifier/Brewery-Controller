
/*
Reads all 8 ADC channels from a pair of ADS1115 located on I2C bus 0, addresses 0x48 and 0x49
Starts at lowest PGA gain, if value can be samepled at higher gain, repeats at that gain
Returns array of 8 values (0x48 AI0, AI1, AI2, AI3, 0x49 AI0, AI1, AI2, AI3) representing voltages.
Voltages can be corrected for calibration and converted to temperature by node-red
*/

#include <iostream>
#include <errno.h>
//#include <cmath>
#include <time.h>

#include <unistd.h>       //Needed for I2C port
#include <fcntl.h>        //Needed for I2C port
#include <sys/ioctl.h>      //Needed for I2C port
#include <linux/i2c-dev.h>    //Needed for I2C port

using namespace std;

const int ADC[2] = {0x48,0x49};
const int AI[4] = {0x4000, 0x5000, 0x6000, 0x7000};

#define oneshot 0x0100

#define startConv 0x8003

#define fsr6_144 0x0000
#define fsr4_096 0x0200
#define fsr2_048 0x0400
#define fsr1_024 0x0600
#define fsr0_512 0x0800
#define fsr0_256 0x0A00

#define SPS8 0x0000
#define SPS16 0x0020
#define SPS32 0x0040
#define SPS64 0x0060
#define SPS128 0x0080
#define SPS250 0x00A0
#define SPS475 0x00C0
#define SPS860 0x00E0


//-----------------------------------------------------------------------

//Converts 16-bit ADC result to float
float convert16Bit(unsigned int rawValue, float fsr){
  signed short int signedValue;
  float result;

  signedValue=rawValue;
  if (rawValue>32767){
    signedValue=0-(~rawValue+1);
  }

  result=(signedValue*fsr)/32768;

  return result;
}


//Reads ADC and returns voltage
float getADCvalues(int device, unsigned short int config){
  unsigned char buffer[2]={0};
  unsigned char result[2]={0};
  signed short int rawResult=0;
  float ohms=-1;
  int i=0;
  int iofile;

    //----- OPEN I2C BUS 0 -----
  char *filename = (char*)"/dev/i2c-0";
  if ((iofile = open(filename, O_RDWR)) < 0){
    cout<<"Failed to open the i2c bus, iofile= "<<open(filename, O_RDWR)<<endl;
    close(iofile);
    return 0;
  }

  //-------Initialize comminications to slave
  if (ioctl(iofile, I2C_SLAVE, device) < 0){
    cout<<"Failed to acquire bus access and/or talk to slave address "<<device<<endl;
    close(iofile);
    return 0;
  }

  buffer[0]=0x01;
  write(iofile, buffer, 1); //select conversion register
  buffer[0]=0x00;
  while((int)buffer[0]<128){
  //  cout<<"checking if conversion is done"<<endl;
    read(iofile, buffer, 2);
  }

  buffer[0]=0x01;
  buffer[1]=config>>8;
  buffer[2]=config%256;
  if (write(iofile, buffer, 3) != 3){    //write configuration, check for errors
    cout<<"Failed to write to the i2c bus, slave address "<<device<<endl;
    close(iofile);
    return 0;
  }     

  buffer[0]=0x00;
  while((int)buffer[0]<128){
  //  cout<<"checking if conversion is done"<<endl;
    read(iofile, buffer, 2);
  }
  buffer[0]=0x00;
  write(iofile, buffer, 1); //select conversion register
  
  if (read(iofile, result, 2) != 2){   //read() returns the number of bytes actually read, if it doesn't match then an error occurred (e.g. no response from the device)
    cout<<"Failed to read from the i2c bus, slave address "<<device<<endl;
    close(iofile);
    return 0;
  }
  
  rawResult=(int)result[0]*256+(int)result[1];
  close(iofile);
//  cout<<rawResult<<endl;

  return rawResult;
}

//--------------------------------------------------------------------------------

int main(int argc, char* argv[]){

  float t[8]={};
  int i=0;
  int j=0;
  int index=0;
  int rawValue=0;
  int newValue=0;

  for(i=0; i<2; i++){
    for(j=0; j<4; j++){
      index=(i*4)+j;
      rawValue=getADCvalues(ADC[i], oneshot+startConv+AI[j]+SPS250+fsr6_144);
      if (rawValue<1297){
        newValue=getADCvalues(ADC[i], oneshot+startConv+AI[j]+SPS250+fsr0_256);
        t[index]=(convert16Bit(newValue, 0.256)/10)/0.00002;
      }
      else if (rawValue<2594){
        newValue=getADCvalues(ADC[i], oneshot+startConv+AI[j]+SPS250+fsr0_512);
        t[index]=(convert16Bit(newValue, 0.512)/10)/0.00002;
      }
      else if (rawValue<5188){
        newValue=getADCvalues(ADC[i], oneshot+startConv+AI[j]+SPS250+fsr1_024);
        t[index]=(convert16Bit(newValue, 1.024)/10)/0.00002;
      }
      else if (rawValue<10376){
        newValue=getADCvalues(ADC[i], oneshot+startConv+AI[j]+SPS250+fsr2_048);
        t[index]=(convert16Bit(newValue, 2.048)/10)/0.00002;
      }
      else if (rawValue<20752){
        newValue=getADCvalues(ADC[i], oneshot+startConv+AI[j]+SPS250+fsr4_096);
        t[index]=(convert16Bit(newValue, 4.096)/10)/0.00002;
      }
      else{
        t[index]=(convert16Bit(rawValue, 6.144)/10)/0.00002;
      }
      cout<<t[index]<<",";
    }
  }
  cout<<endl;
  return 0;
}





