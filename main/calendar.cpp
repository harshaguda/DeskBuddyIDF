
const char* get_month_name(uint8_t month) {
  static const char* months[] = {"", "Jan", "Feb", "Mar", "Apr", "May", "Jun", 
                                 "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  if (month >= 1 && month <= 12) {
    return months[month];
  }
  return "???";
}

const char* get_day_name(uint8_t day) {
  // For simplicity, just return "Mon" for now since we don't have day of week
  // In a real implementation, you'd calculate this from the date
  return "Mon";
}